# `tools/hil/spp_rtcm_mix.py` 使用说明（ADR-0006）

用于验证 ESP32 经典蓝牙 SPP 单条字节流同时承载 **裸 RTCM3 帧** 与 **产品协议帧（`AA 44 18`）** 时的正确性、抗溢出能力与产品往返时延（RTT）。主机以 BlueZ RFCOMM 扮演 `PHONE` 角色连接设备，并通过 UART0 控制台（2 Mbaud）在测试前后核对板端 `rtcm:` 与 `stats:` 计数。

## 1. 环境与前置条件

- **Python 环境**：Python 3 标准库 + `pyserial`（先 `. "$IDF_PATH"/export.sh`，用 IDF 环境里的 `python`，无需额外安装依赖）：
  ```sh
  python tools/hil/spp_rtcm_mix.py --help
  ```
- **主机蓝牙**：Linux BlueZ，Python 需支持 `socket.AF_BLUETOOTH` / `socket.BTPROTO_RFCOMM`。测试主机蓝牙 MAC **不得**位于设备报警器白名单内，确保设备将其识别为 `PHONE` 角色。
- **串口独占**：运行前请关闭 `idf.py monitor`、minicom 等占用 `/dev/ttyACM0` 的工具；若串口被占用，脚本会直接报错提示并退出。

## 2. 常用命令

1. **无板离线自检**（CRC-24Q `"123456789" -> 0xCDE703`、RTCM3 帧生成、产品帧重组匹配、控制台正则解析与判定逻辑）：
   ```sh
   python3 tools/hil/spp_rtcm_mix.py --selftest
   ```
2. **RTCM-only 历元模式**（1 Hz 真实基站混合历元：`1005` 19 B + `1074/1084/1094/1124` 各 100–400 B + `1230` 8 B）：
   ```sh
   python tools/hil/spp_rtcm_mix.py \
       --addr F8:B3:B7:25:D8:B2 --serial /dev/ttyACM0 --product off --epoch-hz 1 --duration 15
   ```
3. **RTCM 突发 + 产品请求混合负载**（`--burst` 每历元一次性写出整组，模拟 NTRIP 突发；`--product cycle` 交错发 `0x07` SET/QUERY 与 `0x01` QUERY）：
   ```sh
   python tools/hil/spp_rtcm_mix.py \
       --addr F8:B3:B7:25:D8:B2 --serial /dev/ttyACM0 --epoch-hz 1 --burst --product cycle --duration 20
   ```
4. **恒定速率模式**（按 `--rtcm-rate` 均匀发送）：
   ```sh
   python tools/hil/spp_rtcm_mix.py \
       --addr F8:B3:B7:25:D8:B2 --serial /dev/ttyACM0 --rtcm-rate 5000 --product cycle --duration 15
   ```
5. **吞吐与溢出拐点扫描（`--scan`）**：依次以 `2k / 5k / 10k / 20k / 40k B/s` 各跑 `--duration` 秒，输出吞吐/丢弃汇总表与 JSON 摘要：
   ```sh
   python tools/hil/spp_rtcm_mix.py \
       --addr F8:B3:B7:25:D8:B2 --serial /dev/ttyACM0 --scan --duration 10 --product cycle --json-out scan.json
   ```

## 3. 主要 CLI 参数

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| `--addr` | `F8:B3:B7:25:D8:B2` | 目标板经典蓝牙 MAC 地址 |
| `--channel` | `1` | RFCOMM 通道号 |
| `--serial` | `/dev/ttyACM0` | 控制台串口设备；传 `none` 可跳过串口比对 |
| `--baud` | `2000000` | 串口波特率 |
| `--duration` | `10.0` | 单轮（或 `--scan` 每档）持续秒数 |
| `--tail-wait` | `1.5` | 发送结束后至少等待排空的秒数（无论是否有串口或产品负载，再读状态与关闭蓝牙） |
| `--epoch-hz` | `1.0` | 历元频率 Hz（未指定 `--rtcm-rate` 时生效） |
| `--rtcm-rate` | `None` | 目标 RTCM 均匀发送速率（B/s）；覆盖历元模式 |
| `--burst` | `False` | 历元模式下每历元一次性 `sendall` 整组 RTCM 帧 |
| `--product` | `cycle` | `off`（纯 RTCM）或 `cycle`（交错 `0x07` SET/QUERY + `0x01` QUERY） |
| `--product-hz` | `20.0` | 产品请求发送频率 Hz |
| `--product-inflight` | `8` | 最大在途未应答产品请求数 |
| `--scan` | `False` | 依次跑 `2k / 5k / 10k / 20k / 40k B/s` 扫描 |
| `--seed` | 当前时间 | 随机载荷种子，便于复现 |
| `--json-out` | `None` | 将完整 JSON 摘要写入指定路径 |
| `--selftest` | `False` | 无板离线自检（不打开蓝牙或串口） |

## 4. 核对与判定规则

1. **测试前**：若启用串口，先发送 `rtcm reset\r`（等待 `OK`）清零板端 RTCM 统计，再发送 `status rtcm\r` 读取基线 `rtcm:` 与 `stats:` 行。若启用 `--product cycle`，在清零前先发送一次 `0x01` 验证 `PHONE` 角色并学习定值应答。
2. **测试后**：无论是否启用串口或产品负载，发送结束后均至少等待 `--tail-wait`（默认 `1.5 s`）让主机蓝牙发送队列与板端接收缓冲区充分排空，再执行串口 `status rtcm\r` 采集或关闭蓝牙会话（关闭时先 `shutdown(SHUT_WR)` 短暂等待再完全关闭）；若启用串口，解析板端：
   - `rtcm: frames=.. bytes=.. crc32=0x........ last_msg=.. rejected_role=.. unknown_bytes=.. product_rejects=.. rtcm_rejects=..`
   - `stats: frames_rx=.. replies_tx=.. write_errors=.. pushes_tx=.. disconnects=.. rx_dropped=..`
3. **判定（`verdict`）**：
   - `PASS`：`rx_dropped` 增量为 `0`，板端与发送端 `rtcm.frames` / `rtcm.bytes` / `rtcm.crc32` 完全一致，产品 `lost == 0`、`content_err == 0`、`host_crc_bad == 0` 且 `rejected_role == 0`。
   - `OVERFLOW_DROPPED`：板端 `rx_dropped` 增量 `> 0`（RX StreamBuffer 溢出丢字节），此时 `rtcm` 计数与 `crc32` 不匹配属于预期现象；用于定位流控/缓冲区溢出拐点（此时产品请求仍应尽量 0 丢失）。
   - `FAIL`：未发生 `rx_dropped` 却出现 RTCM 计数/`crc32` 不一致、产品请求丢失或内容错误、或出现 `rejected_role != 0`。
   - 退出码：无 `FAIL` 返回 `0`，存在 `FAIL` 返回 `1`，连接/串口/参数错误返回 `2`。

## Wi-Fi 配置负载 `web_load.py`

> **认证说明（V3.1.4+ WebAuth）**：默认先调用 `POST /auth/login`（`--user` / `--password`）换取 `rtk_sid` Cookie，随后在 `GET /` 与 `ws://<host>/ws` 请求中自动携带该 Cookie；兼容无鉴权旧固件时可传 `--no-auth`。

离线自检使用 Python 3 标准库。台架运行使用 curl 和 IDF Python 环境中的
`websockets`（已验证 17.3）。让主机连接设备 SoftAP 后运行。

```sh
python3 -I tools/hil/web_load.py --selftest
python -I tools/hil/web_load.py \
    --user admin --password 12345678 \
    --duration 600 --json-out builds/h1-logs/p2-baseline.json
```

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| `--host` | `192.168.10.12` | 设备地址 |
| `--user` | `admin` | WebAuth 登录用户名 |
| `--password` | `12345678` | WebAuth 登录密码 |
| `--no-auth` | 关闭 | 跳过 WebAuth 登录（兼容无鉴权旧固件） |
| `--stage` | `all` | 运行全部阶段，或单选 `home`、`status`、`ack` |
| `--duration` | `600` | 从首个周期状态帧开始计时的秒数 |
| `--json-out` | 无 | 将标准输出中的 JSON 同时写到指定路径 |
| `--selftest` | 关闭 | 离线自检（覆盖 WebAuth 登录 Cookie 提取、首页采样、缺帧与 ack） |

`home` 和 `ack` 各采样 20 次，输出中位数和 P90，单位为毫秒。`status` 按相邻状态帧的
到达间隔统计缺帧，超过 1.5 s 时累计 `round(gap_s) - 1`，全量帧到首个周期帧也按此规则。
采样满 `--duration` 后按 `missing` 判定，非零为 `FAIL`。`uptime_jumps` 记录
`dev.uptime_s` 增量大于 1 的次数，供排查时参考。周期帧的 uptime 须递增，首个周期帧
允许与全量帧同秒。WS 断开、设备发送 `bye` 或 5 s 内未收到状态帧时判 `FAIL`，
原因见 `error`。配置往返交替保存 GGA
最低卫星数的相邻值与原值，异常时会尝试恢复。板端堆和双客户端验收步骤见
[HB.md](../../docs/reports/HB.md)。

## SV3 手机设置延迟应答 `spp_sv3_phone.py`

以 PHONE 角色连接 SPP，验证 0x06/0x33/0x24/0x08 的延迟应答、非法值立即 `02 02`、
设置中途断线（默认 9 轮，超过 `kMaxDeferredReplies=6`）后仍可设置，以及 0x28 Wi-Fi
网页配置。主机需先与设备配对（设备侧 `bt pair open 120`，`bluetoothctl pair` 并确认 passkey）。
结束时恢复原值。

```sh
P=python
$P -u -I tools/hil/spp_sv3_phone.py <MAC> [--sn <SN>] [--ppp-supported]
$P -u -I tools/hil/spp_sv3_phone.py <MAC> --persist state.json   # 保留测试值
# 重启设备后：
$P -u -I tools/hil/spp_sv3_phone.py <MAC> --verify state.json    # 检查持久化并恢复
$P -u -I tools/hil/spp_sv3_phone.py <MAC> --wifi                 # 0x28，最后设备重启进入 Wi-Fi
```

`--ppp-supported` 用于 UM98x；CM680 不支持 PPP，0x33 设置应立即回 `02 02`。
`--wifi` 最后一项通过重连失败判定蓝牙已关闭（BlueZ 对已复位设备常要等监督超时才报断开）。

## 其他 HIL 脚本一览

| 脚本 | 用途 | 常用入口 |
| --- | --- | --- |
| `spp_stress.py` | 经典蓝牙 SPP 压测（`rtt`/`win`/`up`/`upwin`/`bad`），校验往返时延、流水线吞吐与字节窗口流控 | `python3 -I tools/hil/spp_stress.py --help` |
| `spp_gnss_sub.py` | K4 PHONE GNSS 订阅/查询（`0x04`/`0x05`/`0x1F`/`0x21`/`0x22`/`0x23`）与原始语句/协议帧并发分拣验证 | `python3 -u -I tools/hil/spp_gnss_sub.py <MAC>` |
| `ca_test_tool.py` | CA 测试证书样本生成与本地 mock HTTP `/ca*` 契约校验（不接触真实硬件） | `python3 -I tools/hil/ca_test_tool.py --help` |
| `bt_outdoor_hil.py` | 室外 HIL 蓝牙 SPP 记录脚本（C5 / F1–F3 / B5）：订阅 1 Hz GGA，实时解析并带双时间戳落盘 | `python3 tools/hil/bt_outdoor_hil.py <MAC> --out <dir>` |
| `spp_fence_full_hil.py` | PHONE 围栏 10×40 点度分导入、满槽拒绝及回读。默认要求空设备，实测加 `--addr <MAC> --cleanup` | `python3 -I tools/hil/spp_fence_full_hil.py --selftest` |
