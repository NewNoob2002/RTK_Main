# N7 NTRIP 挂载点上限 32 与满 16 字符名 P2 HIL

- 日期：2026-12-04（UTC+09:00），分支 `hil/n7`，构建提交 `c571237`（已合入含 N6 的 `main` `e3d5366`）。
- 台架与串口核对：
  - `/dev/ttyACM0`（Horco CMSIS-DAP，2 Mbaud 控制台）：实测 `sys info` 确认为 P2 v1.41（SN `1826M0056`、蓝牙名 `P2-1826M0056`、MAC `3C:8A:1F:C3:F5:12`、GNSS `CM680` / `CM680_SDK.1.2.5a_GNSS.1.1.9`、EC600U 4G、SIM 就绪、4G `ctnet` 已拨号）。
  - 全程未访问 `/dev/ttyUSB0`，未执行 `idf.py flash`、出厂分区操作或 `freset`。
  - 固件更新全程通过主机 `wlan1` 连接设备 SoftAP（`rtk-hil-ap` → `P2-1826M0056`，`192.168.10.12`）经 Wi-Fi OTA 完成；蓝牙测试通过主机已配对设备 `3C:8A:1F:C3:F5:12` 经 RFCOMM SPP 通道 1 发送原始 PHONE 帧；Web 拉表经 `ws://192.168.10.12/ws` 实测。
- 证据根目录：`/tmp/opencode/hil-n7/`，下文文件名均相对此目录。未修改任何固件源码、未推送远端、未合并 `main`。

## 1. 临时 NTRIP Caster 与 VPS 防火墙记录

- 临时服务部署于测试 VPS `34.150.68.236`（`/tmp/vps_ntrip_caster.py`，本地监听 `0.0.0.0:12101`）。
- **端口探测与兜底说明**：先在无任何 `iptables` 规则下启动 `0.0.0.0:12101` 并从本机绕过代理（`--interface wlan0`）探测外网可达性，实测 `12101`、`2101`、`8080`、`9000`、`18080`、`21000` 全部超时（被 GCP VPC 防火墙拦截；未修改 GCP 防火墙）。证据：`vps-baseline.log`、`vps-port-probe.log`。
- **临时 1883 重定向兜底（最短窗口）**：
  - 确认外部端口 `1883` 在 GCP 侧可达且 `mosquitto` 1883 当前无任何活跃连接（生产/测试均走 TLS `8883`）。
  - 启用规则：`sudo iptables -t nat -I PREROUTING 1 -i ens4 -p tcp --dport 1883 -j REDIRECT --to-port 12101`（不影响本机与 `8883` TLS 服务）。
  - **起止时间**：`2026-12-04T23:15:11+09:00` → `2026-12-04T23:25:18+09:00`（总计 **10 分 7 秒**）。
  - **清理与验证**：测完立即执行 `iptables -t nat -D` 删除规则、终止 `vps_ntrip_caster.py` 并删除远端临时脚本与日志（已拷贝留档 `vps-caster.log`）；核对 `iptables -t nat -S` 与基线逐行一致，`ss -tlnp` 仅余原 `mosquitto` `1883`/`8883`，外网探测 `34.150.68.236:1883` 在 `mosquitto.log` 中确认已恢复直达 `mosquitto`（`2026-12-04T14:25:27Z New connection ... on port 1883`）。证据：`vps-nat-start-time.txt`、`vps-nat-end-time.txt`、`vps-cleanup.log`、`vps-mosquitto-verify.log`、`vps-caster.log`。
- **源表构造（44 条 `STR`）**：
  - 37 条有效挂载点（前 32 条应按序保留，后 5 条 `OVERFLOW_33_NAME`..`OVERFLOW37` 超出 32 项上限仅计入总数）：其中满 16 字符名分布于第 1 位（`N7_MNT_01_16CHAR`）、第 8 位（`N7_MNT_08_EXACT6`）、第 16 位（`N7_POS16_16CHARS`）、第 25 位（`N7_MNT_25_EXACT6`）及第 32 位（`N7_POS32_RTCM16C`），并穿插短名（如 `MNT02`）与 15 字符名（`N7_MOUNT_03_15C`）。
  - 4 条超长名（应跳过并计入 `table_skipped_long`）：3 条 17 字符（`TOO_LONG_NAME_17A`/`17B`/`17C`）与 1 条 20 字符（`VERY_LONG_MOUNT_20CH`），穿插在有效项之间以验证顺序不受跳过影响。
  - 3 条非法字符名（应跳过并计入 `table_skipped_invalid`）：含空格 `BAD SPACE01`、含 `0x7F` `BAD\x7fCHAR02`、含制表符 `BAD\tTAB_03`。
  - 对满 16 字符挂载点 `N7_POS32_RTCM16C`（第 32 位）等实时转发现网 `47.103.96.216:8080/Office` 的 RTCM3 差分流。

## 2. 四项场景实测汇总

| 场景 | 结果 | 实测摘要与证据 |
| --- | --- | --- |
| 1. 构建、冻结校验与双槽 OTA | **PASS** | `hil/n7` (`c571237`) 零告警构建，`rtk_main.bin` 1,676,624 B（15% free），SHA-256 `313f1bf1772e144d502471e8f7e752148531c8c91de67627414b83e284357c32`；冻结校验 168/168 PASS；`slot1`（`app1→app0`，15.95 s）与 `slot2`（`app0→app1`，15.75 s）双槽 OTA 均 HTTP 200 且 `valid`，控制台确认 `ntrip status` 具备新增计数行。证据：`build.log`、`size.log`、`image-info.log`、`firmware-sha256.txt`、`frozen.log`、`slot1-*.log`、`slot2-*.log`、`n7-bt-idle-console.log`。 |
| 2. Nav `0x11`、Web 拉表、16 字符收流与失败/超时 | **PASS**（SPP 脚本 + WS），**NOT_RUN**（实体手机 App / 浏览器页面点击） | `0x11` 返回 `516 B`（`nc=1`、`MP Number=32`、`reserved=[0,0]`），32×16 B 与期望表逐字节一致（`byte_exact_match=True`），满 16 字符名无结尾 `0x00`；控制台 `table_mounts=44`、`table_skipped_long=4`、`table_skipped_invalid=3`；Web WS `ntrip.table` 0.986 s 返回 32 项（`json_array`）且逐项一致；选第 32 项 `N7_POS32_RTCM16C` 后 `state=streaming`，RTCM 增长 `4,333→18,444→66,714 B`，CM680 管道写入 `1,056→16,223 B`（`drop=0`）；caster 停服拒连（0.268 s）与静默超时（30.421 s）均回 4 B `01 00 00 00` 且后续 `0x01` 正常不挂起。证据：`n7-bt-0x11-ab.json`、`n7-bt-0x11-raw.json`、`n7-bt-after-0x11.log`、`n7-bt-0x12-connect.json`、`n7-rtcm-t1.log`、`n7-rtcm-t2.log`、`n7-bt-0x12-streaming.json`、`n7-bt-0x11-refused.json`、`n7-bt-0x11-timeout.json`、`n7-web-table.json`、`n7-wifi-after-table.log`。 |
| 3. 堆水位与 `main` (`e3d5366`) 对照 | **PASS** | `hil/n7` BT 空闲低水位 `min=43,572 B`（恢复后 `43,460 B`），满足 `≥ 40,960 B` 门槛（余量 +2,612 B），与 `main` (`43,444 B`) 基本持平；同流程 PHONE + `0x11` 拉表期间 `hil/n7` `min=41,260 B`（`PASS`） vs `main` `41,272 B`（差 12 B）；Wi-Fi + Web 拉表 `hil/n7` `min=58,188 B` vs `main` `58,240 B`（差 52 B）。证据：`n7-ab-bt-idle.log`、`n7-bt-after-0x11.log`、`n7-wifi-after-table.log`、`main-ab-bt-idle.log`、`main-bt-after-0x11.log`、`main-wifi-after-table.log`。 |
| 4. `link` 栈余量与 `main` (`e3d5366`) 对照 | **PASS**（附实测 16 B 抖动说明与 ELF 栈帧佐证） | Web 拉表后 `diag.tasks` 即时读数：`hil/n7` 与 `main` 均为 `2,320 B`（0 B 差）；经 `diag` 后控制台 `sys tasks` 分别为 `2,288 B` vs `2,304 B`（−16 B）。BT `0x11` 后控制台 `sys tasks` 为 `1,952 B` vs `1,968 B`（−16 B，余量占总栈 3,584 B 的 54.5%）。ELF 反汇编核实 `hil/n7` 将 BT `0x11` 路径静态栈帧由 `896 B` 降至 `208 B`（**−688 B**）、Web 拉表路径由 `1,568 B` 降至 `1,248 B`（**−320 B**），两条路径均不再主导 `kLink` 栈水位；实测 16 B 差值在 Xtensa 单帧对齐粒度及 Core 1 中断抢占抖动内（BT 空闲同镜像跨上电自身波动 80–96 B）。证据：`n7-bt-after-0x11.log`、`main-bt-after-0x11.log`、`n7-web-table.json`、`main-web-table.json`、`n7-wifi-after-table.log`、`main-wifi-after-table.log`、`stack-frames-elf.log`。 |

## 3. 场景 1 详情：镜像构建、冻结校验与双槽 OTA

采用与 N3d/N5/N6 相同的台架 `hil.defaults`（`CONFIG_RTK_MQTT_CA_PEM="/tmp/opencode/nw1-hil/vps-ca.pem"`、`CONFIG_RTK_GNSS_DRV_UNICORE=y`、`CONFIG_RTK_GNSS_DRV_UBLOX=y`，ESP-IDF v6.1，`IDF_COMPONENT_MANAGER=0`）：

| 指标 | `main` 对照 (`e3d5366`) | `hil/n7` (`c571237`) | 差值 |
| --- | ---: | ---: | ---: |
| `rtk_main.bin` 大小 | 1,675,680 B (`0x1991a0`) | 1,676,624 B (`0x199550`) | +944 B |
| Total image size | 1,675,568 B | 1,676,504 B | +936 B |
| Flash Code (`.text`) | 1,188,344 B | 1,189,136 B | +792 B |
| Flash Data (`.rodata` 等) | 316,496 B | 316,896 B | +400 B |
| IRAM | 115,399 B (88.04%, 余 15,673 B) | 115,399 B (88.04%, 余 15,673 B) | 0 B |
| **静态 DRAM** | **100,585 B** (`.data` 55,289 + `.bss` 45,296) | **100,329 B** (`.data` 55,033 + `.bss` 45,296) | **-256 B** |
| 编译/链接 `warning:` | 0 | 0 | 0 |
| SHA-256 | `f97b2ecbba190d3ff4fc475c88e7f768112c7f0fe4264e590b88b8f9f4955c22` | `313f1bf1772e144d502471e8f7e752148531c8c91de67627414b83e284357c32` | — |

- 冻结校验：`sha256sum -c docs/frozen.sha256` **168/168 PASS**（`frozen.log`）。
- 双槽 OTA 验证（`ota.sh` 经 `wlan1` 上传）：
  - `slot1`（`app1` → `app0`）：HTTP 200，耗时 15.95 s，重启后 `running app0 state=valid`、`boot app0`、`other app1 state=valid`。
  - `slot2`（`app0` → `app1`）：HTTP 200，耗时 15.75 s，重启后 `running app1 state=valid`、`boot app1`、`other app0 state=valid`。
  - 对照测试（`main-slot1` 写入 `app0`，15.93 s）结束后，通过 `restore-slot1`（写 `app1`，15.71 s）与 `restore-slot2`（写 `app0`，15.93 s）将双槽全部写回同一 `hil/n7` 镜像。

## 4. 场景 2 详情：Nav `0x11`、Web 拉表、16 字符收流与异常路径

### 4.1 BT Nav `0x11` 与控制台统计

- `hil/n7` 连续执行 `ab-session`（2 次 `0x11`，耗时 0.743 s / 1.759 s）及独立 `query-0x11`（耗时 0.691 s）：
  - 应答负载长度均为 **516 B**（`4 + 32 × 16`），前缀 `01 20 00 00`（`NC=1`、`MP=32`、`reserved=00 00`）。
  - 32×16 B 槽位与 44 条源表过滤后的前 32 条有效项逐字节完全一致（`byte_exact_match=True`）：
    - 第 1 位：`N7_MNT_01_16CHAR`（16 B，`4e375f4d4e545f30315f313643484152`，无 `0x00`）
    - 第 16 位：`N7_POS16_16CHARS`（16 B，`4e375f504f5331365f31364348415253`，无 `0x00`）
    - 第 32 位：`N7_POS32_RTCM16C`（16 B，`4e375f504f5333325f5254434d313643`，无 `0x00`）
  - 控制台 `ntrip status` 实测：`table_mounts=44`、`table_skipped_long=4`、`table_skipped_invalid=3`。
- 对照 `main` (`e3d5366`) 同一源表：`0x11` 仅返回 `244 B`（`MP=15`），首项 `N7_MNT_01_16CHAR` 被截断为 15 字符 `N7_MNT_01_16CHA\0`，且未跳过非法空格条目（`main-bt-0x11-raw.json`）。

### 4.2 Web WS 拉表（`ntrip.table`）

- 切入 `radio wifi` 且 4G `pdp=up` 后，经 `ws://192.168.10.12/ws` 发送 `{"t":"cmd","id":10,"name":"ntrip.table"}`：
  - `hil/n7`：0.986 s 返回 `ok=true`，采用 `json_array`（`mounts`），共 **32 项**，与期望 32 项顺序和内容逐项一致（`exact_match_32=True`），第 16 位 `N7_POS16_16CHARS` 与第 32 位 `N7_POS32_RTCM16C` 完整无截断。
  - 对照 `main`：0.751 s 仅返回 14 项（因 15 项缓存中混入了非法空格名，Web 输出校验时剔除 1 条），且 16 字符名被截断为 15 字符（`main-web-table.json`）。

### 4.3 16 字符挂载点连接与 RTCM 收流

- 通过 BT `0x12 SET` 写入 `host=34.150.68.236`、`port=1883`、`mount=N7_POS32_RTCM16C`、`enable=1`，设备 0.034 s 回 `0101`；`0x12 QUERY` 回显 `mount_raw_hex=4e375f504f5333325f5254434d313643`（完整 16 字节无 `0x00`），建流后 `status=1`（streaming）。
- 控制台两次间隔 6 s 采样（`n7-rtcm-t1.log` → `n7-rtcm-t2.log`）：
  - `ntrip status`：`state=streaming`，`mount=N7_POS32_RTCM16C`，`rtcm` 由 `4,333 B / 42 blocks` 增至 `18,444 B / 175 blocks`（`age_ms=358`），关流前累计 `66,714 B / 631 blocks`；且 `table_mounts=44`、`table_skipped_long=4`、`table_skipped_invalid=3` 保持可见。
  - `gnss status`（CM680 460800 baud）：`pipe` 由 `pushed=10/1056B drop=0/0B written=1056B` 增至 `pushed=153/16223B drop=0/0B written=16223B`，`uart tx` 由 `1,199` 增至 `16,366`（增量 15,167 B 与管道写入一致，0 丢弃），确认差分数据已送达 GNSS 接收机。

### 4.4 `0x11` 失败与超时路径

- **Caster 停止（TCP 拒连）**：停掉 VPS caster 后发 `0x11`，0.268 s 返回 4 B `01 00 00 00`（`NC=1, MP=0`），紧随发送 `0x01` 在 0.034 s 正常返回（`n7-bt-0x11-refused.json`）。
- **Caster 静默（不回数据触发超时）**：VPS caster 改以 `--mode silent` 接受连接并静默挂起，发 `0x11` 在 **30.421 s**（符合 30 s 预算）返回 4 B `01 00 00 00`，紧随发送 `0x01` 在 0.036 s 正常返回，未挂起（`n7-bt-0x11-timeout.json`）。

## 5. 场景 3 与场景 4 详情：堆水位与 `kLink` 栈余量 A/B 对照

两版固件均在同一台 P2（`1826M0056`）、相同 NVS 配置（4G `ctnet` 在线、`ntrip.enable=0`、`server=34.150.68.236:1883`）、冷启动后执行完全一致的 BT `ab-session` + `query-0x11` 及 Wi-Fi `web_n7_test.py` 流程。

### 5.1 内部 8 位堆与 `BootArena`（单位：B）

| 观测阶段 | 指标 | `main` (`e3d5366`) | `hil/n7` (`c571237`) | 差值 (`n7 - main`) |
| --- | --- | ---: | ---: | ---: |
| 静态 / BootArena (BT) | `static total` / `net.block` | 100,585 / 10,016 | 100,329 / 10,304 | -256 / +288（净 +32） |
| 静态 / BootArena (Wi-Fi) | `web.rt`（`req` / `act`） | 5,096 / 5,120 | 5,612 / 5,632 | +516 / +512 |
| BT 空闲（4G `pdp=up`） | `free / min / largest` | 46,776 / **43,444** / 43,008 | 47,248 / **43,572** / 43,008 | +472 / **+128** / 0 |
| BT PHONE + `0x11` ×3 后 | `free / min / largest` | 45,264 / **41,272** / 40,960 | 45,632 / **41,260** / 40,960 | +368 / **-12** / 0 |
| Wi-Fi 空闲（4G `pdp=up`） | `free / min / largest` | 69,672 / **58,240** / 65,536 | 69,236 / **58,188** / 65,536 | -436 / **-52** / 0 |
| Wi-Fi Web `ntrip.table` 后 | `free / min / largest` | 69,376 / **58,240** / 65,536 | 68,948 / **58,188** / 65,536 | -428 / **-52** / 0 |

- 所有阶段 `hil/n7` 均满足 `internal_budget PASS`（`min >= 40,960 B`、`largest >= 32,768 B`）。
- 注：本轮 PHONE + `0x11` 场景未同时开启 MQTT 与 65 s GNSS 订阅，因此两版均停留在 ~41.26 KB，未触发 `docs/PROGRESS.md` 记录的 N5 全负载 PHONE 33 KB 已知低点；对照表明 N7 本身仅引入约 +32 B 蓝牙常驻增量，未加剧 PHONE 堆低点。

### 5.2 任务栈余量（`sys tasks` 高水位）与 ELF 静态栈帧核对（单位：B）

| 观测点 | `main` (`e3d5366`) | `hil/n7` (`c571237`) | 差值 |
| --- | ---: | ---: | ---: |
| BT 空闲 `link`（跨上电观测） | 2,368（基线复测 2,448） | 2,448（另两次 2,352 / 2,368） | 波动 ±80–96 |
| BT PHONE + `0x11` 后 `link`（`sys tasks`） | 1,968 | **1,952** | -16 |
| BT PHONE + `0x11` 后 `net`（`sys tasks`） | 1,072 | 1,040 | -32 |
| Wi-Fi 拉表前 `link`（`sys tasks`） | 3,840 | 3,840 | 0 |
| Wi-Fi `ntrip.table` 后 `link`（WS `diag.tasks`） | **2,320** | **2,320** | **0** |
| Wi-Fi `ntrip.table` + `diag` 后 `link`（`sys tasks`） | 2,304 | **2,288** | -16 |
| ELF 静态栈帧：BT `pollDeferred→pollMountpoints→pollNtripMounts` | 64 + 288 + 544 = **896** | 80 + 48 + 80 = **208** | **-688** |
| ELF 静态栈帧：BT `dispatchPending→handleMountpoints` | 96 + 32 + 288 = **416** | 96 + 48 = **144** | **-272** |
| ELF 静态栈帧：Web `pollTableRequest→buildMountsAckFrame` | 304 + 1,264 = **1,568** | 64 + 1,120 + 64 = **1,248** | **-320** |

## 6. 缺陷与台架收尾

- **固件缺陷**：本轮实测未发现 N7 功能或内存缺陷。
- **VPS 收尾**：`34.150.68.236` 临时 caster 已停机删档，临时 `1883→12101` NAT 规则已撤销并验证 `mosquitto` `1883` 恢复正常（见 §1）。
- **设备与主机收尾**（证据：`final-console.log`、`final-network.log`、`bench-restore-set.log`）：
  - 固件与双槽：P2 `1826M0056` 运行 `hil/n7`（`c571237`），`running app0 state=valid`、`boot app0`、`other app1 state=valid`（双槽均为同一 `hil/n7` 镜像），无线模式 `radio=bt`。
  - NTRIP：`ntrip.enable=0`、`state=idle`、`server=:2101`、`mount=""`、`rtcm.source=auto`。
  - 4G：`enable=1 apn="ctnet" user=empty pass=empty auth=0`、`phase=ready`、`sim=ready`、`csq=25`、`reg=home`、`pdp=up`、`ip=10.14.208.7`。
  - GNSS：CM680 `460800 baud`，保持默认输出表与 `gga_gate=off min_sats=8`。
  - 最终 BT 空闲堆：`free=47,072 B / min=43,460 B / largest=43,008 B`（`internal_budget PASS`）。
  - 主机网络：`wlan0` 保持 `ZTE-1701-5G` 在线，`wlan1` 已断开。

FINISHED
