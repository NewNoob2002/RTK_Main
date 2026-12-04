# N8 Nav LTE 页首查预热与缩短首等 P2 HIL

- 日期：2026-12-05（UTC+09:00），分支 `hil/n8`，构建提交 `4be665b`（对照 `main` `fd39f3c`，即 `RTK_Main/RTK_main/builds/bench-main` 同等 HIL 配置）。
- 台架与串口核对：
  - `/dev/ttyACM0`（Horco CMSIS-DAP，2 Mbaud 控制台）：每次操作前经 `sys info` 核对确认为 P2 v1.41（SN `1826M0056`、蓝牙名 `P2-1826M0056`、MAC `3C:8A:1F:C3:F5:12`、GNSS `CM680`、EC600U 4G + 中国电信 SIM）。
  - 全程未访问 `/dev/ttyUSB0`，未执行 `idf.py flash`、出厂分区改动或 `freset yes`（保留手机 BT 白名单，见 §2 说明），未改动 VPS。
  - 固件更新全程经主机 `wlan1` 连接设备 SoftAP（`rtk-hil-ap` → `P2-1826M0056`，`192.168.10.12`）通过 Wi-Fi OTA 完成；手机端通过 `adb -s AN6B025327000816` 与 `/tmp/opencode/nav09/ui.sh` 驱动真实 SingularNav（`com.singularxyz.singularnav`，蓝牙 MAC `68:58:A0:EC:C0:7E`）。手机时钟比主机慢约 `59m 58.55s`（下文对时均已标明）。
- 证据根目录：`/tmp/opencode/hil-n8/`，下文文件名除显式给出仓库路径外均相对此目录。未修改固件源码、未推送远端、未合并 `main`。

## 1. 构建、冻结校验与双槽 OTA

采用与 N7 及 `bench-main` 完全一致的台架 `hil.defaults`（`CONFIG_RTK_MQTT_CA_PEM="/tmp/opencode/nw1-hil/vps-ca.pem"`、`CONFIG_RTK_GNSS_DRV_UNICORE=y`、`CONFIG_RTK_GNSS_DRV_UBLOX=y`，ESP-IDF v6.1，`IDF_COMPONENT_MANAGER=0`）：

| 指标 | `main` 对照 (`fd39f3c`, `bench-main`) | `hil/n8` (`4be665b`) | 差值 (`n8 - main`) |
| --- | ---: | ---: | ---: |
| `rtk_main.bin` 大小 | 1,676,624 B (`0x199550`) | 1,676,864 B (`0x199640`) | +240 B |
| Total image size | 1,676,504 B | 1,676,748 B | +244 B |
| Flash Code (`.text`) | 1,189,136 B | 1,189,380 B | +244 B |
| Flash Data (`.rodata` 等) | 316,896 B | 316,896 B | 0 B |
| IRAM | 115,399 B (88.04%, 余 15,673 B) | 115,399 B (88.04%, 余 15,673 B) | 0 B |
| **静态 DRAM** | **100,329 B** (`.data` 55,033 + `.bss` 45,296) | **100,329 B** (`.data` 55,033 + `.bss` 45,296) | **0 B** |
| 编译/链接 `warning:` | 0 | 0 | 0 |
| SHA-256 | `f736d4516c9e70a87104caaeba870ffa30be4fcc93a050a609ff1f03150cfa50` | `7dfca48cb8d6cc18f647e46c8c4b6f1fa271727f4859a69667d93ec943f50332` | — |

- **冻结校验**：`sha256sum -c docs/frozen.sha256` **168/168 OK**（`frozen.log`）。
- **双槽 OTA 验证**（`ota.sh` 经 `wlan1` 上传并核对 SN 与 SHA-256）：
  - `n8-slot1`（`app0` → `app1`）：HTTP 200，耗时 `15.768 s`，重启 30 s 后确认 `running app1 state=valid`、`boot app1`、`other app0 state=valid`（`n8-slot1-*.log`、`n8-slot1-ota-response.json`）。
  - `n8-slot2`（`app1` → `app0`）：HTTP 200，耗时 `15.915 s`，重启 30 s 后确认 `running app0 state=valid`、`boot app0`、`other app1 state=valid`（`n8-slot2-*.log`、`n8-slot2-ota-response.json`）。
  - 确认双槽均为同一 `hil/n8`（`4be665b`）有效镜像，随后切回 `radio=bt` 并断开 `wlan1`。

## 2. 六项 HIL 场景实测汇总

> 状态制备方法说明：依据 `RTK_main/main/modules/storage/StorageModule.cpp:951-956`，系统重启启动时 `net_view_ = NetConfigView{}` 将内存态 `navProbeAllowed` 初始化为 `true` 并加载 NVS 中的 `net.enable`；因此场景 1/2/5 使用 `config set net.enable 0` + `sys reboot` 进入等价出厂的 `net.enable=0 && navProbeAllowed=true` 状态，避免 `freset yes` 清除手机 BT 白名单。场景 4 则在不断电重启的情况下由控制台执行 `config set net.enable 0`（走 `commitApn(..., navStandby=false)`）使 `navProbeAllowed=false`。

| 序号 | 场景 | 结果 | 实测摘要与证据 |
| --- | --- | --- | --- |
| HIL-1 | 出厂状态（`net.enable=0` 且 `navProbeAllowed=true`）：Nav 连接后等 ≥ 10 s 再进 LTE 页 | **PASS** | Nav 连上 22 ms 后首帧即触发 `net: PWREN high`（`[ 218.802]`→`[ 218.824]`），5.64 s 后 `[ 224.462]` `sim=ready`；等 ≥ 10 s 后首次进入 LTE 页，首屏即显示 `Status=off`、`SIM state=READY`、`Signal strength=26`，无超时报错。证据：`s1-connect-serial.log`、`s1-lte-first-screen.png`、`s1-lte-ui.txt`、`s6-n8-phone-nav-net0.log`。 |
| HIL-2 | 连接后立即（≤ 3 s）进 LTE 页：记录首屏结果与 0x09 应答时刻 | **PASS** | 连接触发 `PWREN high`（`[  75.138]`）后 `+1.889 s` 进入 LTE 页；logcat 测得点击 `Work mode` 发起的 0x09（手机 `00:53:28.822`）在 **`+2.420 s`**（`00:53:31.242`，符合 `kGsmProbeWaitMs=2400 ms`）收到应答（早于 Nav ~2.57–3.06 s 重发），紧随进入 LTE 页发送的 0x09（`00:53:29.867`）在 `+33 ms` 获快照应答；首屏显示 `SIM state=NOT_INSERTED`、`Signal strength=0`，**Nav 正常收下无 `Timed out waiting for WIRELESS_NETWORK`**（符合任务卡 §4 已知 6 s 冷启动剩余情况）；待机采样完成后重入立即显示 `READY / 23`。证据：`s2-run.log`、`s2-serial.log`、`s2-logcat.txt`、`s2-nav-logcat.txt`、`s2-lte-3s.png`、`s2-lte-3s-ui.txt`、`s2-lte-8s.png`、`s2-lte-reenter.png`、`s2-lte-reenter-ui.txt`。 |
| HIL-3 | Survey App 或 `sender != 0` 连接：不上电 | **BLOCKED** | 手机未安装 Survey App；主机（`2C:9C:58:C4:65:92`）蓝牙因板端先前测试清过绑定，经 `bt pair open 60` 与 `bluetoothctl` 配对失败（`AuthenticationFailed` / `Paired: no`），按协调指令不再反复尝试并清理主机临时 `bt untrust`。替代证据：主机回归测试 `main_concurrent_nav_lte_prewarm` / `main_preempt_nav_lte_prewarm`（常规 + ASan/UBSan 均通过）已覆盖 `sender=0x02`（Survey）不触发预热。证据：`host-bt-pair.log`、`RTK_main/tools/main_host_check/MainHostCheck.cpp:4420-4424`、`RTK_main/builds/n8-host2-logs/G2-main_host_check.log`、`RTK_main/builds/n8-host2-logs/G2b-main_host_check-asan.log`。 |
| HIL-4 | 4G 主动关闭（`navProbeAllowed=false`）：Nav 连接不上电 | **PASS** | 4G `ready` 后由控制台执行 `config set net.enable 0` 主动关闭（`phase=off`、`navProbeAllowed=false`），随后 Nav 连接并停留 14 s 再进入 LTE 页：串口仅见 `BT_APPL: new conn_srvc`，**零 `net: PWREN high`、零 `off->power_on`**；LTE 页即时显示 `Status=off`、`SIM state=NOT_INSERTED`、`Signal strength=0`；结束后 `net status` 仍为 `phase=off`、`bt status` 确认 `PHONE 68:58:A0:EC:C0:7E` 在线。证据：`s4-active-disable-cmd.log`、`s4-before-console.log`、`s4-serial.log`、`s4-lte-screen.png`、`s4-lte-ui.txt`、`s4-after-console.log`。 |
| HIL-5 | 待机 5 min 后自动断电；再次连接重新预热 | **PASS** | 续接场景 1 的待机上电（`[ 218.824]` `PWREN high`），断开 Nav 后连续录串口：于 `[ 519.783]`（**实测 300.96 s** = 5 min + QPOWD 优雅关机）出现 `net: PWREN low` 与 `phase standby->off`；约 106 s 后再次连接 Nav，`[ 625.871]` 建链后 84 ms（`[ 625.955]`）立即重新触发 `net: PWREN high`，5.65 s 后（`[ 631.605]`）`sim=ready`，进入 LTE 页首屏即显示 `READY / 26`。证据：`s5-standby5m-serial.log`、`s5-reprewarm-lte.png`、`s5-reprewarm-ui.txt`。 |
| HIL-6 | 堆/栈：BT 空闲与 PHONE 会话低水位与 `main` 对照 | **PASS** | 静态 DRAM / BootArena 增量均为 `0 B`；BT 空闲低水位 `n8` vs `main` 几乎完全持平（`net=1`: `43,452` vs `43,440 B`, `+12 B`; `net=0`: `43,432` vs `43,440 B`, `-8 B`，均 `internal_budget PASS`，`link` 栈同为 `2,448 B`）；实体 Nav PHONE 会话低水位 `n8`（`38,984 B` / `39,016 B`）与 `main`（`38,992 B`）持平（差 `-8 B` / `+24 B`，属 N5 既有全会话堆低点，非 N8 引入），`link` 栈 `1,040 B`（占 3,584 B 的 29.0% 余量）。证据：`initial-console.log`、`s6-main-bt-idle-net1.log`、`s6-main-bt-idle-net0.log`、`s6-n8-bt-idle-net1.log`、`s6-n8-bt-idle-net0-clean.log`、`s6-n8-phone-nav-net0.log`、`s6-n8-phone-nav-net1.log`。 |

## 3. 场景 1 详情：出厂等价态会话预热（等待 ≥ 10 s 进入 LTE 页）

1. 前置状态：`config set net.enable 0` + `sys reboot`，核对 `sn=1826M0056`、`net status` 为 `phase=off`、`bt status` 为 `sessions 0 / 2`（`s6-n8-bt-idle-net0-clean.log`）。
2. 启动串口录制（`s1-connect-serial.log`），在手机 SingularNav 点击连接 `P2-1826M0056`（未打开 Work mode / LTE 页）：
   - `01:43:44.429 W (218802) BT_APPL: new conn_srvc id:26, app_id:255`
   - `01:43:44.830 [ 218.824] [SYS] net: PWREN high`（建链后仅 **22 ms** 即由首帧触发预热上电）
   - `01:43:44.830 [ 218.824] [SYS] net: phase off->power_on sim=unknown reg=unknown L0 csq=99`
   - `01:43:48.034 [ 221.895] [SYS] net: phase sim_check->standby`
   - `01:43:50.637 [ 224.462] [SYS] net: phase standby->standby sim=ready reg=unknown L0 csq=99`（上电后 **5.64 s** SIM ready）
3. 等待 ≥ 10 s 后于 `01:44:52.384` 点击 `Work mode` → `Rover configuration` → `Network rover` 首次进入 LTE 页：
   - 首屏（`s1-lte-first-screen.png`、`s1-lte-ui.txt`）：`Status=off`、`APN=CMNET`、`SIM state=READY`、`Signal strength=26`，无任何超时或重试提示。
   - 控制台 `net status`（`s6-n8-phone-nav-net0.log`）：`phase=standby`、`sim=ready`、`csq=26`。

## 4. 场景 2 详情：连接后立即（≤ 3 s）进 LTE 页与 2400 ms 首等观测

1. 重启板子回到干净 `net.enable=0`、`phase=off`、`sessions 0 / 2`；同步主机/手机时钟（`host=01:53:15` vs `phone=00:53:13`，按点击 `Network rover` 精确对时：`Host = Phone + 01:00:01.448`）。
2. 连续录制串口（`s2-serial.log`）与手机 logcat（`s2-logcat.txt`），点击连接 `P2-1826M0056` 后实时检测 `net: PWREN high` 并立即点击 `Work mode` → `Rover configuration` → `Network rover`（`s2-run.log`）：
   - `01:53:28.956 [ 75.121]`：BT SPP 建链（手机 `00:53:27.305` `RFC_STATE_SABME_WAIT_UA -> UA`）。
   - `01:53:29.357 [ 75.138]`：首帧触发 `net: PWREN high`（建链后 17 ms）。
   - `01:53:30.184`（`+0.800 s`）：点击 `Work mode`；logcat 显示手机于 `00:53:28.797` / `00:53:28.822` 经 RFCOMM 发送查询帧（含 0x09，触发固件 `kGsmProbeWaitMs = 2400 ms` 延迟等待）。
   - `01:53:31.273`（**`+1.889 s` ≤ 3 s**）：点击 `Network rover` 进入 LTE 页；手机于 `00:53:29.867` 发送 LTE 页 0x09 查询（此时处于 `gsmProbeWaiting` 期间，固件按 `kSnapshot` 立即回快照，手机 BT UART 于 `00:53:29.900` 即 **`+33 ms`** 唤醒收包）。
   - `00:53:31.242`（手机时钟，距 `00:53:28.822` 精确 **`+2.420 s`**，符合 `kGsmProbeWaitMs = 2400 ms` + 传输抖动）：手机 BT UART 收到延迟应答唤醒（`Received IBS_WAKE_IND: 0xFD`），早于 Nav ~2.57–3.06 s 重发门限；此后直至 `00:53:34.868` 再无重试或超时。
   - `01:53:34.514`（进入 LTE 页后 `+3.241 s`，早于模块 `[ 80.787]` `01:53:35.164` SIM ready）截屏与 UI dump（`s2-lte-3s.png`、`s2-lte-3s-ui.txt`）：`Status=off`、`SIM state=NOT_INSERTED`、`Signal strength=0`（非 `--`，且**无 `Operation failed: Timed out waiting for WIRELESS_NETWORK`**），证实 Nav 正常收下 2.4 s 内的快照应答。
   - `+8.0 s` 停留页（`s2-lte-8s.png`）保持不变（Nav 页内不轮询）；返回并重新点击 `Network rover`（`s2-lte-reenter.png`、`s2-lte-reenter-ui.txt`）立即显示 `SIM state=READY`、`Signal strength=23`。

## 5. 场景 3 详情：Survey / `sender != 0` 连接不上电（BLOCKED + 主机替代证据）

- **阻塞原因**：测试手机 `AN6B025327000816` 未安装 SingularSurvey；尝试按任务卡方案使用主机（`2C:9C:58:C4:65:92`）以 `spp_sv3_phone.py` `SENDER_SURVEY` 连接 `P2-1826M0056`（`3C:8A:1F:C3:F5:12`）时，因板端先前 `freset` 清除过主机旧绑定，RFCOMM 返回 `[Errno 13] Permission denied`；进一步打开板端 `bt pair open 60` 并用 `bluetoothctl` 配对仍返回 `org.bluez.Error.AuthenticationFailed` / `Paired: no`（证据：`host-bt-pair.log`）。按协调者指令不反复重试，立即执行 `bt pair close` 与 `bt untrust 2C:9C:58:C4:65:92` 清理主机临时记录，保留手机白名单不受影响。
- **替代证据（主机测试，代码路径一致）**：
  - `RTK_main/tools/main_host_check/MainHostCheck.cpp:4420-4424` 在 `nav_lte_prewarm` 场景中打开 `kPhone` 会话并发送 `sender=0x02`（`SENDER_SURVEY`）帧，断言 `CHECK(!rt.mailbox.takeNavProbe())`，证实 `BtLinkModule::maybePrewarmNavLte` 对 `appKindFromSender(sender) != AppKind::kNav` 不投递预热请求。
  - 已在 `hil/n8` 常规与 ASan/UBSan 双构建中全部通过：`RTK_main/builds/n8-host2-logs/G2-main_host_check.log`（`#69 main_concurrent_nav_lte_prewarm`、`#158 main_preempt_nav_lte_prewarm`）及 `RTK_main/builds/n8-host2-logs/G2b-main_host_check-asan.log`。

## 6. 场景 4 详情：主动关闭 4G（`navProbeAllowed=false`）不上电

1. 先设 `config set net.enable 1` 使 4G 进入 `phase=ready`，再由控制台执行 `config set net.enable 0`（`s4-active-disable-cmd.log`，不重启，此时 `navProbeAllowed=false`），等待 8 s 核对 `s4-before-console.log` 为 `enable=0`、`phase=off`、`sessions 0 / 2`。
2. 启动串口录制（`s4-serial.log`），手机 SingularNav 连接 `P2-1826M0056`，停留 14 s 后再进入 LTE 页并等待 3 s：
   - 串口日志全长仅 1 行：`02:00:06.866 W (473028) BT_APPL: new conn_srvc id:26, app_id:255`——**零 `net: PWREN high`、零 `phase off->power_on`**。
   - LTE 页（`s4-lte-screen.png`、`s4-lte-ui.txt`）：即时返回快照 `Status=off`、`SIM state=NOT_INSERTED`、`Signal strength=0`，无超时。
   - 结束后控制台核对（`s4-after-console.log`）：`sessions 1 / 2`（`PHONE 68:58:A0:EC:C0:7E` 在线），`net status` 保持 `phase=off`。

## 7. 场景 5 详情：待机 5 min 自动断电与再次连接重新预热

1. 延续场景 1 的待机周期（首次 `PWREN high` 位于 `[ 218.824]` / `01:43:44.830`），于 `01:46:24` 断开 Nav（`RFCOMM_DisconnectInd`）并持续录串口（`s5-standby5m-serial.log`）。
2. 自动断电观测：
   - `01:48:45.990 [ 519.783] [SYS] net: PWREN low`
   - `01:48:45.990 [ 519.784] [SYS] net: phase standby->off sim=ready reg=unknown L0 csq=23`
   - 实测待机持续时长：`519.783 - 218.824 = 300.959 s`（符合 `kNavStandbyMs = 5 min` + QPOWD 优雅关机）。
3. 再次连接复预热：
   - `01:50:31.523 W (625871) BT_APPL: new conn_srvc id:26, app_id:255`
   - `01:50:32.123 [ 625.955] [SYS] net: PWREN high`（重连后 84 ms 即重新上电）
   - `01:50:32.123 [ 625.955] [SYS] net: phase off->power_on ...` → `01:50:37.731 [ 631.605] [SYS] net: phase standby->standby sim=ready`（5.65 s SIM ready）。
   - 等待 ≥ 10 s 后进入 LTE 页（`s5-reprewarm-lte.png`、`s5-reprewarm-ui.txt`）：首屏即显示 `Status=off`、`SIM state=READY`、`Signal strength=26`。

## 8. 场景 6 详情：堆与任务栈低水位与 `main` (`fd39f3c`) 对照

均在同一台 P2（`1826M0056`）、同款 `hil.defaults` 下实测（单位：字节 B）：

### 8.1 内部 8 位堆与 `BootArena`

| 观测阶段 | 指标 | `main` (`fd39f3c`) | `hil/n8` (`4be665b`) | 差值 (`n8 - main`) | 证据 |
| --- | --- | ---: | ---: | ---: | --- |
| 静态 / BootArena | `static total` / `boot_arena actual` | 100,329 / 51,392 | 100,329 / 51,392 | **0 / 0** | `main-size.log`、`size.log`、`s6-*-bt-idle-net1.log` |
| BT 空闲（`net=1, ready`） | `free / min / largest` | 47,056 / **43,440** / 43,008 | 47,100 / **43,452** / 43,008 | +44 / **+12** / 0 | `s6-main-bt-idle-net1.log`、`s6-n8-bt-idle-net1.log` |
| BT 空闲（`net=0, off`） | `free / min / largest` | 47,120 / **43,440** / 43,008 | 47,080 / **43,432** / 43,008 | -40 / **-8** / 0 | `s6-main-bt-idle-net0.log`、`s6-n8-bt-idle-net0-clean.log` |
| PHONE 会话（`Nav`, `net=0 standby`） | `free / min / largest` | —（`main` 无预热） | 42,084 / **38,984** / 40,960 | vs `main` PHONE: **-8** | `s6-n8-phone-nav-net0.log` |
| PHONE 会话（`Nav`, `net=1 ready`） | `free / min / largest` | 42,012 / **38,992** / 40,960 | 41,964 / **39,016** / 40,960 | -48 / **+24** / 0 | `initial-console.log`、`s6-n8-phone-nav-net1.log` |

- BT 空闲两档 `hil/n8` 均满足 `internal_budget PASS`（`min >= 40,960 B`、`largest >= 32,768 B`），与 `main` 差值在 ±12 B 内。
- 实体手机 Nav PHONE 会话期间，两版固件内部堆低水位均位于 ~39.0 KB（`main 38,992 B` vs `n8 38,984–39,016 B`，`largest` 均为 `40,960 B`），为 `docs/PROGRESS.md` 既已记录的 PHONE 会话基线水位，N8 未引入额外堆消耗。

### 8.2 任务栈余量（`sys tasks` 高水位，单位：B）

| 任务（总栈） | `main` BT 空闲 (`net=1`) | `n8` BT 空闲 (`net=1`) | `main` BT 空闲 (`net=0`) | `n8` BT 空闲 (`net=0`) | `main` PHONE (`Nav`) | `n8` PHONE (`Nav`, `net=0/1`) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `link` (3,584) | 2,448 | **2,448** (0) | 2,448 | **2,448** (0) | 1,152 | **1,040** (-112, 余 29.0%) |
| `io` (3,072) | 864 | 864 | 864 | 864 | 672 | 672 |
| `spp_worker` (2,048) | 1,568 | 1,568 | 1,440 | 1,440 | 880 | 880 |
| `net` (3,072) | 720 | 720 | 1,728 | 1,776 | 720 | 1,520 / 720 |
| `oled` (3,072) | 544 | 544 | 640 | 672 | 480 | 512 / 544 |
| `BTU_TASK` (3,584) | 2,520 | 2,504 | 2,488 | 2,520 | 1,704 | 1,784 |
| `BTC_TASK` (2,816) | 1,364 | 1,220 | 1,332 | 1,364 | 1,364 | 1,364 |

- BT 空闲状态下 `n8` 与 `main` 的 `link`、`io`、`spp_worker`、`net` 栈余量完全一致；PHONE 会话期间 `n8` 的 `link` 栈余量为 `1,040 B`（占 3,584 B 的 29.0%，仍具充足余量；对照 `main` 初始连接快照为 `1,152 B`，差 `-112 B`，对应 `SessionSink::onFrame` → `maybePrewarmNavLte` 及完整 LTE 页交互路径）。

## 9. 台架恢复与收尾核对

证据：`final-console.log`、`final-nav-lte-ui.txt`、`final-network.log`。

- **固件与双槽**：P2 `1826M0056` 双槽均保持同一 `hil/n8`（`4be665b`）有效镜像：`running app0 state=valid`、`boot app0`、`other app1 state=valid`，无线模式 `radio=bt`。
- **4G 与 NTRIP**：`net.enable=1`、`apn=""`（与测试前一致，中国电信 SIM 自动拨号可用）、`phase=ready`、`sim=ready`、`csq=23`、`pdp=up`、`ip=10.28.47.112`；`ntrip.enable=0`、`state=idle`（原 NTRIP 服务器/挂载点/密码配置保留未清除）。
- **手机 BT 白名单与连接**：全程未执行 `freset`，主机临时 `trust` 已撤销，手机 `68:58:A0:EC:C0:7E` 保留在白名单且实测处于 `PHONE` 连接态（`final-nav-lte-ui.txt`：`Status=on`、`SIM state=READY`、`Signal strength=23`）。
- **主机环境**：`wlan0` 保持 `ZTE-1701-5G` 在线，`wlan1` 已断开，无残留 `serlog.py` 进程；未修改 VPS，未执行 `git push` 或合并。

FINISHED
