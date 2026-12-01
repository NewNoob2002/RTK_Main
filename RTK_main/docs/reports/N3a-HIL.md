# N3a MQTT — HIL 报告

日期：2026-12-01，执行：Architect。分支 `feat/n3a-mqtt`（实现 03ad100、文档 d79a3f3、控制台修复 33903e8）。

## 1. 环境

| 项 | 值 |
|---|---|
| 设备 | P2 整机 SN `1826M0056`，`/dev/ttyUSB0` 控制台，Wi-Fi SoftAP OTA 刷入 |
| 模块 | EC600U，`AT+QGMR` = `EC600UEUABR03A03M08_01.200.01.200`，APN `ctnet`，CSQ 22 |
| 固件 | 测试用 `builds/N3a-hil/rtk_main.bin`：诊断版 1,765,568 B 跑 §2 大部分项；收尾刷回不含诊断扩展的 1,765,408 B（分区余 10%），复测上线 PASS、`app0 valid`、回到 BT，`CONFIG_RTK_MQTT_CA_PEM` 指向测试 broker CA（构建产物，未入库）；另含仅本次诊断用的 `net at` 只读白名单扩展（`AT+CCLK?`、`AT+QLTS=2`、`AT+QFLST`，未提交） |
| Broker | 测试 VPS mosquitto 2.0.18，8883 TLS 1.2，ECDSA P-256 证书；ACL 按 username=SN |
| 场地 | 室内，无定位（`fix=none`），NTRIP 经 4G 串流中 |

## 2. 结果

| 项 | 结果 | 证据 |
|---|---|---|
| 控制台 `mqtt status` | **初测 FAIL → 已修** | 白名单 `commandNames` 漏登记 `mqtt`；33903e8 修复，主机 238/238（normal + ASan） |
| TLS 建链 | **初测 FAIL → 部署侧修复** | 模块回 `bad certificate`，`+QMTOPEN` 结果 5。时钟正确（`+CCLK: "26/12/01,13:02:04+00"`），CA 文件 `UFS:n3a_2bbe99374cd797ca.pem` 599 B 与源一致，主机 openssl 校验通过。服务器证书改签为 SAN `DNS:34.150.68.236,IP:34.150.68.236` 并加 `keyUsage=critical,digitalSignature` 后首次重试即连上。两项同时改，未单独隔离；推断主因是模块只按 dNSName 匹配（待 N3b 前单独验证）。已写入协议 §1 |
| CA 复用 | PASS | 重启后不重传（文件名含内容哈希，大小匹配复用） |
| 上线 retain | PASS | `p2/1826M0056/online` retain `{"online":true}` |
| 遥测 | PASS | `v1/devices/me/telemetry` 间隔 5 s；无定位时省略 `gga`：`{"warn_status":"0","client_id":"1826M0056"}` |
| `dev.caps` | PASS | `{"slots":0,"max_points":0,"types":0,"sounds":0,"proto":[1]}` |
| `dev.status` | PASS | `{"net":"online","fix":"none","set_ver":0,"alarm":0}` |
| 重复 id | PASS | id 102 两次得到相同应答 |
| 未知 op / `v=2` | PASS | `code=2 UNSUPPORTED` |
| 截断 JSON（可取 id） | PASS | `code=1 BAD_REQUEST` |
| 无 id | PASS | 丢弃，`rx_dropped=1` |
| 含 `\u0000`、`</script>` 的多余字段 | PASS | 正常应答，未崩溃 |
| 旧版 warning 下行 | PASS | `warning 2 precision=4.000`（仅解码发布，驱动报警属 N3b） |
| broker 重启恢复 | PASS | connects 1→2，自动重连 |
| 4G 模块硬复位（`net reset`） | PASS | 约 7 s 后以新 IP 重连；broker 关闭旧会话时发布遗嘱 `{"online":false}`，随后设备发 `{"online":true}`；connects 3 |
| NTRIP 并发 | PASS | 全程 `streaming`，`age_ms` < 1 s；复位后恢复 streaming |
| 发布失败 | PASS | `pub_fail=0`（93 次） |
| 堆 | PASS | free 47,640 B，min 44,300 B，largest 43,008 B，`internal_budget PASS`（BT 模式） |
| 栈 HWM | PASS | net 1,216 B 余量 / 3,584 B；link 2,176 B；io 1,184 B |
| exec | 备注 | `overruns=1 max_rnd=24 ms`，发生在启动/OTA 阶段，未复现 |

## 3. 未验证

- 有定位时 `gga` 字段内容与 Q1 门控（室内无定位）。
- keepalive 超时触发的遗嘱（本次遗嘱由会话接管触发）；`ev:"net"` 事件（断开未达阈值）；`ev:"boot"` 未被观测（订阅晚于首连）。
- Web MQTT 设置页实机显示（mock E2E 已过；Wi-Fi 配网模式下 MQTT 按设计不建链）。
- 关机 `QMTDISC` 序列时长、低电断链。
- 生产 CA/证书与域名方案。

## 4. 测试设施改动（非仓库）

测试 broker 服务器证书改签（原证书留 `server.crt.ip-only.bak`）；新增设备账号（保留供 N3b）；临时观测账号已删除。凭据未写入仓库。
