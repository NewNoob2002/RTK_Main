# N6 同一服务 NVS 配置合并为单条记录 P2 HIL

- 日期：2026-12-04（UTC+09:00），分支 `hil/n6`，构建提交 `0e0b396`。
- 台架与串口核对：
  - `/dev/ttyACM0`（Horco CMSIS-DAP，2 Mbaud 控制台）：实测 `sys info` 确认为 P2 v1.41（SN `1826M0056`、蓝牙名 `P2-1826M0056`、MAC `3C:8A:1F:C3:F5:12`、GNSS `CM680` / `CM680_SDK.1.2.5a_GNSS.1.1.9`、EC600U 4G、SIM 就绪），与 `HIL-n5.md`、`HIL-n3d.md` 同一主台架。本轮通过 `wlan1` 连接设备 SoftAP（`rtk-hil-ap` → `P2-1826M0056`）完成双槽 Wi-Fi OTA 更新，并覆盖全部 6 项 N6 HIL 场景（含 4G、NTRIP、Web 设置页与蓝牙 SPP）。
  - `/dev/ttyUSB0`（CH340）：按后续台架更正说明，该口为另一台正在充电的设备，不属于本次台架。在收到更正前，仅对该口发送过只读探测命令（不同波特率下发送 `sys info` 及 115200 波特率下发送 `versiona`，收到 Unicore 模块的 `$command,...,response:` 错误应答）；**未对其执行任何写入、擦除、烧录或 OTA 操作**，收到更正后立即停止并不再访问该口。
  - 无独立 E1 测试板接入本机 USB，因此未执行 `idf.py flash` 串口直烧测试板路径。
- 证据根目录：`/tmp/opencode/hil-n6/`，下文文件名均相对此目录。未改动任何固件源码、VPS 配置、远端分支或 `docs/frozen.sha256`。

## 1. 镜像与双槽 OTA

- **构建**：PASS。ESP-IDF v6.1，`IDF_COMPONENT_MANAGER=0 idf.py -B builds/hil-n6 -DSDKCONFIG="$PWD/builds/hil-n6/sdkconfig" -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;builds/hil-n6/hil.defaults" build`（继承 N3d/N5 台架配置：`CONFIG_RTK_MQTT_CA_PEM="/tmp/opencode/nw1-hil/vps-ca.pem"`、`CONFIG_RTK_GNSS_DRV_UNICORE=y`、`CONFIG_RTK_GNSS_DRV_UBLOX=y`）。
  - 编译链接 `warning:` 计数：**0**。
  - `rtk_main.bin` 大小：**1,675,680 B**（`0x1991a0`，最小 app 分区 `0x1e0000`，剩余 `0x46e60` B / 15%；较 HIL-n5 镜像 `1,679,072 B` 减少 3,392 B）。
  - `idf.py size`：Flash Code `1,188,344 B`，Flash Data `316,496 B`，IRAM `115,399 B`（88.04%），DRAM `100,585 B`（`.data` 55,289 B + `.bss` 45,296 B），Total image size `1,675,568 B`。
  - SHA-256：`802aacc24d6f7b76dad82ee401b702375ae59ab3d3632aff5c32cbafa149a673`。
  - 冻结文件校验：`sha256sum -c docs/frozen.sha256` **168/168 PASS**。
  - 证据：`build-config.log`、`build.log`、`size.log`、`image-info.log`、`firmware-sha256.txt`、`frozen.log`。
- **双槽 Wi-Fi OTA**：PASS。同一 SHA-256 镜像经 `wlan1` 先后写入 `app0` 与 `app1`：
  - `slot1`（`app1` → `app0`）：HTTP 200，耗时 23.67 s，重启后 `running app0 state=valid`、`boot app0`、`other app1 state=valid`。
  - `slot2`（`app0` → `app1`）：HTTP 200，耗时 22.38 s，重启后 `running app1 state=valid`、`boot app1`、`other app0 state=valid`。
  - 证据：`slot1-image.log`、`slot1-ota.log`、`slot1-current-console.log`、`slot2-image.log`、`slot2-ota.log`、`slot2-current-console.log`。

## 2. 分区表核对与出厂数据保护

- 分区表（`RTK_main/partitions.csv`）核对：`nvs`（`0x9000`，`0x5000`）用于系统 NVS（含出厂备份命名空间 `facbk` 及蓝牙/Wi-Fi 配置），`spiffs`（`0x3D0000`，`0x20000`）用于用户配置 NVS（含出厂权威命名空间 `fac` 及用户命名空间 `gnss`/`rtk`/`link`/`dbg`/`boot`/`net`/`ntrip`/`fence`）。
- 擦除方式：使用固件内置 `freset yes`（调用 `nvs_store_erase_user()`），仅清空用户命名空间及系统 NVS 的蓝牙/Wi-Fi 键，不触碰 `fac` 与 `facbk`。
- 擦除前后出厂数据对比（完全一致）：
  - **擦除前**（`baseline-extra.log`、`s1-pre-erase.log`）：`sn = 1826M0056`，`phone.sn_pn = 313832364D303035360000000000000031333232313930333031303332000000`（SN `1826M0056` / PN `1322190301032`）。
  - **擦除后**（`s1-post-erase.log`）及**测试结束**（`final-console.log`）：`sn = 1826M0056`，`phone.sn_pn` 逐字节完全一致。

## 3. 六项场景实测结果

| 场景 | 结果 | 实测过程与证据 |
| --- | --- | --- |
| 1. 擦除配置分区后上电默认值与无 NVS 错误 | **PASS** | `freset yes` 重启后完整采集启动日志，全过程无任何 NVS 报错或校验失败告警。启动摘要：`SN loaded: 1826M0056`、`Whitelist loaded, 0 entries`、`gnss.config: 0 saved, 2 default`、`gnss.base: 0 saved, 1 default`、`gnss.cache: 0 saved, 3 default`、`phone: 1 saved, 4 default`（保留的 1 项为 `fac/pn`）、`bt: 0 saved, 1 default`、`debug: 0 saved, 4 default`、`net: ready ... en=0`。`config` 显示 `gnss.config` 全部 6 项、`gnss.base` 全部 10 项均为 `default` 且无 `error`；`gnss base` 为 `rover / survey / min=20s acc=1.50m timeout=120s / msm=4`；`net` 为 `enable=0 apn="" user="" auth=0 phase=off`；`ntrip` 为 `enable=0 host="" port=2101 mount="" user="" gga_interval=10 rtcm.source=auto state=idle`；围栏 10 槽均为 `unknown`（预期清空）。证据：`s1-pre-erase.log`、`s1-freset-boot.log`、`s1-post-erase.log`。 |
| 2. 基站固定坐标与自测模式持久化及枚举名 | **PASS（软件重启）**，**NOT_RUN（物理断电）** | **固定坐标**：设 `gnss base fixed 31.230416 121.473701 12.345`、`gnss out rtcm msm 7`、`gnss out rtcm 1005 0.5`、`gnss mode base`，`sys reboot` 重启后启动日志报 `gnss.base: 1 saved, 0 default` 并自动下发 `MODE BASE 31.230416000 121.473701000 12.345` 与 `RTCM1005 COM1 2`、`RTCM1077..1127 COM1 1`；`config gnss` 显示 `mode = 1 (base)`、`base_type = 1 (fixed)`、`rtcm_out = blob(14B)`、`msm = 7`，`gnss base` 坐标与 RTCM 速率完全保持。**自测模式**：设 `gnss base survey 45 0.75 240`、`gnss out rtcm msm 4`，重启后 `config gnss` 显示 `mode = 1 (base)`、`base_type = 0 (survey)`、`svy_s = 45`、`svy_acc_cm = 75`、`svy_to_s = 240`、`msm = 4`，`gnss status` 进入 `state=survey-wait base_type=survey`。切回 `gnss mode rover` 后 `config gnss` 显示 `mode = 0 (rover)`。台架无远程可控物理断电开关，物理断电标 NOT_RUN。证据：`s2-fixed-before.log`、`s2-fixed-boot.log`、`s2-fixed-after.log`、`s2-survey-before.log`、`s2-survey-boot.log`、`s2-survey-after.log`、`s2-rover-restore.log`。 |
| 3. GNSS 速率 / GSV / 输出表 / GGA 门控与 `baud` 单键 | **PASS（软件重启）**，**NOT_RUN（物理断电）** | 设 `gnss rate 5`、`gnss out GSV 0`、`gnss out BESTPOSB 1`、`gnss out GGA 0.2`、`gnss gate on min_sats 12`、`gnss baud 230400`。`sys reboot` 重启后启动日志显示 `gnss.config: 2 saved, 0 default`（`cfg_v1` + `baud`）、`UART2 started, 230400 baud`、`detected CM680 at 230400`，启动下发 `GPGGA COM1 0.2` 与 `LOG COM1 BESTPOSB ONTIME 1`（未下发 `GPGSV`）。重启后核对：`config gnss` 显示 `rate = 5`、`out = blob(18B)`、`gga_gate = 1`、`gga_min_sats = 12`、`baud = 230400`；`gnss out` 显示 `GGA=0.2`、`GSV=0`、`BESTPOSB=1`；`gnss status` 显示 `baud 230400`、`gga_gate=on min_sats=12 blocked=yes`；`config get` 逐项一致。随后恢复 `460800` 并执行 `gnss freset yes`，验证 `gnss.config`/`gnss.base`/`gnss.cache` 全部恢复 `default` 且 `phone.sn_pn` 不变。注：`cfg_v1` 中遗留字段 `gsv` 保持默认值 `1`，GSV 周期开关由 `out` 表（`gnss.out.gsv=0`）持久化生效，与 N6 源码设计一致。证据：`s3-before-reboot.log`、`s3-reboot-boot.log`、`s3-after-reboot.log`、`s3-baud-restore.log`、`s3-gnss-freset.log`、`s3-after-gnss-freset.log`。 |
| 4. 4G 开关与 APN 持久化及关闭保持 | **PASS（软件重启）**，**NOT_RUN（物理断电）** | **拨号就绪前重启（N6 行为变化）**：写入 `net.apn=n6.test.apn`、`net.user=n6user`、`net.pass=n6pass`、`net.auth=1`、`net.enable=1`，确认 `phase=sync`、`pdp=down`、`pending PDP` 时立即 `sys reboot`；重启后启动日志报 `net: ready ... en=1`，`config get` 与 `net status` 均保持 `enable=1 apn="n6.test.apn" user=set pass=set auth=1`。**有效 APN 拨号与重启**：改设 `net.apn=ctnet`、`net.user=""`、`net.pass=""`、`net.auth=0`、`net.enable=1`，等待 `phase=ready`、`pdp=up`；重启后仍为 `enable=1 apn="ctnet" auth=0`，重新拨号 `pdp=up`（IP `10.120.126.6`）。**关闭 4G 后重启**：设 `net.enable=0` 并重启，启动日志报 `net: ready ... en=0`，重启后 `net.enable=0`、`phase=off` 且保留 `apn="ctnet"`。另在场景 6B 验证了蓝牙 `0x09` 写入/关闭与重启保持。证据：`s4a-before-early-reboot.log`、`s4a-early-reboot-boot.log`、`s4a-after-early-reboot.log`、`s4b-set-ctnet.log`、`s4b-wait-pdp.log`、`s4b-reboot-boot.log`、`s4b-after-reboot.log`、`s4c-disable-before.log`、`s4c-disable-boot.log`、`s4c-disable-after.log`。 |
| 5. NTRIP 配置持久化与 0x12 读写 | **PASS（软件重启 + SPP 脚本）**，**NOT_RUN（物理断电 / 真实手机 App）** | **控制台写入**：设 `ntrip.host=47.103.96.216`、`ntrip.port=8080`、`ntrip.mount=Office`、`ntrip.user=n6ntrip_u`、`ntrip.pass=n6ntrip_p`、`ntrip.gga_interval=15`、`rtcm.source=ntrip`、`ntrip.enable=1`；重启后 `ntrip status` 与 `config get` 全部字段保持（`password ***`）。**Web 写入**：在 `#/ntrip` 页读回上述值并改为 `ntrip.web.n6:2103` / `WEB_MNT` / `webntrip` / `gga=20` / `rtcm.source=auto`，重启后控制台和蓝牙 `0x12` 均完整读回（含明文密码 `webpw`）。**蓝牙 `0x12` 写入**：经 RFCOMM SPP 发送 112 B `0x12 SET`（`ntrip.bt12.n6:2105` / `BT12_MNT` / `bt12user` / `bt12pass` / `enable=1`），35 ms 内回 `0101`；`sys reboot` 重启后 `0x12 QUERY` 回 112 B 全字段一致，且控制台确认原 `ntrip.gga_interval=20` 与 `rtcm.source=auto` 均未被覆盖。证据：`s5-console-before.log`、`s5-console-boot.log`、`s5-console-after.log`、`s6-web-write.json`、`s6-bt-query-initial.json`、`s6-bt-set-0x12.json`、`s6-bt-reboot-boot.log`、`s6-bt-query-after-reboot.json`、`s6-bt-console-after-reboot.log`。 |
| 6. Web 设置页与蓝牙协议读写回归 | **PASS（真实 Web 页 + BT SPP 脚本）**，**NOT_RUN（手机 App 实体操作）** | **Web UI（Playwright Chromium 直连 `http://192.168.10.12`）**：依次访问 `#/gnss`、`#/output`、`#/network`、`#/ntrip`，读回控制台先前写入的全部配置；通过页面控件修改 `gnss.rate=2`、`gnss.out.bestposb=1`、`gnss.gga_gate.enabled=1`、`gnss.gga_gate.min_sats=10`、`net.apn=web.apn.n6`、`net.auth=2`、`net.user=webuser`、`net.pass`、`net.enable=1`、`rtcm.source=auto`、`ntrip.host=ntrip.web.n6`、`ntrip.port=2103`、`ntrip.gga_interval=20`、`ntrip.mount=WEB_MNT`、`ntrip.user=webntrip`、`ntrip.pass`，16/16 笔 WS `set` 全部返回 `ok: true`，页面刷新与 `sys reboot` 重启后控制台回读全部一致。**蓝牙 SPP（`bt_n6_test.py` 复用 `tools/hil/spp_sv3_phone.py`）**：配对连接 `P2-1826M0056`（`3C:8A:1F:C3:F5:12`），验证 `0x01`（136 B，SN `1826M0056`）、`0x0D`（32 B，`[1,1,0]`、`baud=115200`、`u16@28=218`）、`0x09`（96 B 读回 Web 写入值且密码全零；`0x09 SET` 写入 `bt09.apn.n6`/`bt09user`/`auth=3`/`enable=1` 回 `0101` 并重启保持；`0x09 SET enable=0` 回 `0101` 并重启后保持 `enable=0` 且保留 APN）、`0x12`（见场景 5）。台架无手机实体 App，手机端实操标 NOT_RUN。证据：`s6-web-write.json`、`s6-web-reboot-boot.log`、`s6-web-after-reboot.log`、`s6-bt-pair.log`、`s6-bt-query-initial.json`、`s6-bt-set-0x09.json`、`s6-bt-query-after-reboot.json`、`s6-bt-disable-0x09.json`、`s6-bt-disable-boot.log`、`s6-bt-query-after-disable.json`。 |

## 4. NVS 条目统计与内存占用

所有启动日志均无 NVS 错误（`grep` 检出 0 条）。各阶段启动时 `StorageModule::logNvsUsage()` 记录的 NVS 统计如下：

| 阶段 | `nvs` 分区 used / free / total | `spiffs` 分区 used / free / total | 证据日志 |
| --- | ---: | ---: | --- |
| 场景 1：`freset yes` 擦除后首次上电 | 160 / 470 / 630 | 19 / 48,365 / 48,384 | `s1-freset-boot.log` |
| 场景 2：写入 `gnss/base_v1`（固定坐标）+ `gnss.cache` | 162 / 468 / 630 | 26 / 48,358 / 48,384 | `s2-fixed-boot.log` |
| 场景 2：改写 `gnss/base_v1`（自测模式，原地覆盖） | 162 / 468 / 630 | 26 / 48,358 / 48,384 | `s2-survey-boot.log` |
| 场景 3：追加 `gnss/cfg_v1` + `gnss/baud` | 162 / 468 / 630 | 33 / 48,351 / 48,384 | `s3-reboot-boot.log` |
| 场景 4：`gnss freset` 后写入 `net/apn_v3`（4A） | 162 / 468 / 630 | 25 / 48,359 / 48,384 | `s4a-early-reboot-boot.log` |
| 场景 4：4G 拨号与关闭重启（4B / 4C） | 162 / 468 / 630 | 28 / 48,356 / 48,384 | `s4b-reboot-boot.log`、`s4c-disable-boot.log` |
| 场景 5：追加 `rtk/ntrip_v1` | 162 / 468 / 630 | 35 / 48,349 / 48,384 | `s5-console-boot.log` |
| 场景 6：Web + 蓝牙配对并写入 `cfg_v1` / `apn_v3` / `ntrip_v1` | 167 / 463 / 630 | 41 / 48,343 / 48,384 | `s6-bt-reboot-boot.log`、`s6-bt-disable-boot.log` |
| 台架恢复后重启（GNSS 默认 + 4G `ctnet` + NTRIP 关闭） | 167 / 463 / 630 | 32 / 48,352 / 48,384 | `bench-restore-boot.log` |

运行期内部 8 位堆（`sys mem`）：擦除后 BT 空闲 `free=48,020 B / min=44,200 B / largest=43,008 B`；全流程恢复且 4G 在线后 `free=47,076 B / min=43,572 B / largest=43,008 B`（均满足 `internal_budget PASS`，`min >= 40,960 B`、`largest >= 32,768 B`）。

## 5. 缺陷与台架收尾

- **固件缺陷**：本轮实测未发现 N6 存储合并相关的固件缺陷。
- **台架恢复（供下一项 N7 HIL 使用）**：
  - 镜像与无线：P2 `1826M0056` 运行 `app1`（`app0`/`app1` 均为同一 N6 镜像且 `valid`），无线模式 `bt`，蓝牙配对窗口已关闭，SN/PN 与测试前一致（`1826M0056` / `1322190301032`）；主机 `wlan0` 保持 `YanFa_WiFi_5G`，`wlan1` 已断开。
  - GNSS：`gnss freset yes` 后重启恢复全部默认（`gnss.config`、`gnss.base` 均为 `default`），CM680 自动运行于 `460800 baud`（`state running`、`cache_baud=460800`、`gga_gate=off min_sats=8`、`BESTPOSB=0.5s`）。
  - NTRIP：已关闭并清空测试配置（`ntrip.enable=0`、`state=idle`、`server=:2101`、`rtcm.source=auto`）。
  - 4G（按擦除前 `baseline-console.log` 基线恢复并确认拨号有 IP；注：`s1-pre-erase.log` 系升至 N6 尚未擦除旧键时采集，N6 不读旧 `apn_v2`，原基线为 `ctnet` / 空用户 / 空密码 / `auth=0`）：
    ```text
    [net]
      config         enable=1 apn="ctnet" user=empty pass=empty auth=0
      phase          ready
      sim            ready
      imei           867951076726757
      csq            16
      reg            home
      pdp            up
      ip             10.210.182.60
      link           baud=460800 channel=ok
      recovery       level=L0 count=0 backoff_ms=0
      conn0/1/2      state=idle fails=0
    ```
  - 证据：`final-console.log`、`final-network.log`、`bench-restore-set.log`、`bench-restore-boot.log`、`bench-restore-final.log`。

FINISHED
