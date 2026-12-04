# N3d MQTT 身份 P2 HIL

- 日期 2026-12-04，分支 `hil/n3d`，构建提交 `5936e39`。
- 台架 P2 v1.41，SN `1826M0056`，EC600U 4G，测试 VPS `34.150.68.236:8883`（Mosquitto 2.0.18，TLS 1.2）。控制台 `/dev/ttyACM0`（2 Mbaud），OTA 经 `wlan1` 和设备 SoftAP，`wlan0` 保持原网络。Nav 用 Bluetooth Classic SPP 通道 1 发送原始 PHONE 帧。
- 证据根目录为 `/tmp/opencode/hil-n3d/`。以下文件名均相对此目录，MQTT 口令、原始 NVS 记录及 CA 内容不进入证据日志。

## 镜像与台架前置

ESP32 VPS CA 版未插桩应用镜像构建 PASS。应用镜像 1,677,088 B，SHA-256 `dcdd60a1ad9b8f0b7fae70debe106590528e5fc3ae0f8b2d83f56f5bc4fcc7a8`，保存在 `RTK_main/builds/hil-n3d/rtk_main.bin`。镜像校验及冻结文件 168/168 通过，内嵌 CA 与 VPS 当前 CA 的 DER 内容一致。编译和链接无 `warning:`，配置阶段有 10 条 CMake 告警。证据 `build.log`、`image-info.log`、`firmware-sha256.txt`、`frozen.log`、`ca-match.log`。

16:00:32（UTC+09:00）USB 集线器断开，`ttyUSB0` 消失，目标在 16:03:34 被 broker 超时断开。16:07 台架恢复，经 `ttyACM0` 的 `sys info` 确认目标 SN。原固件在 `app0`，无线模式 `bt`，MQTT 在线。证据 `usb-recheck.log`、`vps-target-last.log`、`console-final-recheck.log`、`original-console.log`。

原固件的 MQTT 口令只写，无法经正常控制台读回。复用上一轮已构建的 134 B 记录采集镜像，经 Wi-Fi OTA 启动到 `app1`，只读备份原 NVS 记录至权限 0600 的内存临时目录。该镜像 SHA-256 为 `ef653224096532dd543eea2dbc8c297610fe1eea436ea8f40b77b932ba2994c4`。原配置为 MQTT 启用、`34.150.68.236:8883`、TLS 1.2、内置 CA、间隔 5 s、SN 登录。证据 `capture-baseline-ota.log`、`capture-baseline-after.log`、`original-config.redacted.json`。

## 七个场景

| 场景 | 结果 | 实测与证据 |
| --- | --- | --- |
| ① 134 B 旧记录升级，按 SN 上线 | PASS | 未擦除配置分区。N3d 首次启动到 `app0` 后，MQTT 为 `idle`、主机空、端口 8883、TLS 1.2、间隔 5 s、两项有效身份均为 `1826M0056 (sn)`。初次启动的旧口令清空未直接读回。经控制台恢复原配置和原口令后，设备和 broker 均确认 SN 上线。0x33 的 86/89 B 查询回 SN、密码全零，CA 扩展为 `01 00 00`。S0 `dev.caps` 宣告 12/12 操作，首发 `code=0`。证据 `n3d-first-ota.log`、`n3d-default-console.log`、`restore-original-settings.log`、`n3d-sn-online.log`、`nav-sn-query.log`、`sn-s0-caps.jsonl` |
| ② 0x33 平台身份和围栏 | PASS | 写入 `metro-unit-001` / `subway1` 及临时口令，ACK `01 01`，86/89 B 回读身份正确且密码全零。MQTT 观察者收到 `p2/1826M0056/online` 的离线与重新上线，以及 `p2/1826M0056/evt` 的两条 `fence.changed`。测试服务的 list/get/patch 均首发成功，`code=0`，无 schema 错误。槽 1 的 `led_warn` 翻转后写回，8 条记录 CRC 和 SHA-256 逐条一致，`set_ver` 127→129，槽 1 版本 53→55。证据 `nav-platform-set.log`、`nav-platform-readback.log`、`platform-events.jsonl`、`platform-fence-final.jsonl` |
| ③ 错误密码与退避 | PASS | 0x33 只改口令后，控制台报 `conn:5 not authorized`，失败次数升至 4。实测同一档位退避 3577→1473 ms 与 6721→5167 ms。写回正确临时口令后恢复平台身份在线，错误及退避清零。证据 `nav-wrong-password.log`、`wrong-password-console.log`、`correct-password-console.log` |
| ④ 账号 ACL 改绑其他 SN | 已知限制 | 改绑至 `p2/HIL-N3D-OTHER/#` 并断开重连后，设备持续报告 `state=online`、`last_step=none`、`last_error=0`。Mosquitto 2.0.18 在 MQTT 3.1.1 下仍向无读取权限的 `p2/1826M0056/req` 返回 SUBACK QoS 1，同时阻止业务消息投递，固件无法从该 SUBACK 检出错绑。围栏服务 `dev.status` 等待 40.008 s 后结果为 `unknown`。平台以目标设备业务请求无响应判断链路不可用。正确 ACL 恢复后平台身份重新上线。证据 `vps-acl-other-sn.log`、`bad-acl-console.log`、`bad-acl-after-console.log`、`platform-bad-acl-request.jsonl`、`vps-bad-acl-suback.jsonl`、`acl-recovered-console.log` |
| ⑤ 同 Client ID 踢线及重连 | PASS | 第二客户端用 `metro-unit-001` 接入，broker 关闭原设备连接。约 8 s 后设备重连，broker 关闭第二客户端，随后设备恢复 `online`、连接计数 4→5。证据 `vps-duplicate.log`、`duplicate-client.jsonl`、`duplicate-console.log` |
| ⑥ 0x33 写回 SN 与 Web 清空 | PASS（回落和拒绝），NOT_RUN（16 B 等长接受） | Client ID 和 Username 各用满 16 B 无 NUL 的非 SN 值写入，均回 `02 02`，原设置保持。原样写回 NUL 填充的 9 B SN 回 `01 01`。恢复原 SN 口令后，控制台重新显示两项 `(sn)` 和 `online`。WebSocket 清空两项均获 ACK，恢复原口令后以 SN 上线。实际 Web 页的两个输入框也通过清空、保存及刷新回读。目标 SN 长 9 B，不能覆盖 16 B 无 NUL 且逐字节等于本机 SN 的接受分支。证据 `nav-reject16.log`、`nav-sn-writeback.log`、`nav-sn-restored-console.log`、`web-clear-identities.jsonl`、`web-sn-restored-console.log`、`web-ui-actual-clear.jsonl` |
| ⑦ 重启持久性与任务栈 | PASS（软件），NOT_RUN（物理断电） | `sys reboot` 后读到 `reset_reason=software`、uptime 4 s，86/89 B 回读与重启前逐项一致，原 broker、启用位、端口、CA 扩展、TLS、间隔及两项平台身份保持，临时口令通过重新鉴权验证。收到 SN 主题 `dev.boot`。平台身份阶段 kLink/kNet 栈余量最小实测分别为 784/720 B，重启后采样为 2016/720 B。台架没有远程可控供电或开机按键。证据 `platform-reboot-identity.log`、`platform-before-reboot-console.log`、`platform-before-reboot-nav.log`、`platform-after-reboot-console.log`、`platform-after-reboot-nav.log`、`platform-reboot-events.jsonl` |

实际 Web 页面复测的准备阶段，连续用三条控制台命令设置 Client ID、Username 和临时口令后，MQTT 持续报 `mqtt_cfg:-100 AT failed` 并退避。此时 Web 页面仍能清空并保存两项身份，控制台读回 `(sn)`。写回原口令后在 25 s 内仍处于退避，经软件重启，以 SN 恢复上线和发布。该现象观察到一次，未采集具体失败的 AT 命令。证据 `web-ui-fixture-console.log`、`web-ui-fixture-online.log`、`web-ui-actual-clear.jsonl`、`web-ui-sn-online.log`、`web-ui-recovery-reboot.log`、`web-ui-sn-after-reboot.log`。

## 首轮台架恢复

PASS。两次 N3d OTA 使用同一 SHA-256 的未插桩镜像，分别写入 `app0` 和 `app1`，均返回 HTTP 200。最终运行及启动槽为 `app1`，另一槽为 `app0`，两槽均为 `valid`。设备无线模式为 `bt`，配对窗口关闭。未执行恢复出厂或删除配对。主机 `wlan0` 保持原连接，`wlan1` 最终回到原连接。

原 broker、口令、TLS 1.2 和 5 s 间隔已恢复，两项身份为空且按 SN 生效。最终 MQTT 在线，`pub_ok=17`，`rx_dropped=0`，kLink/kNet 余量为 2208/720 B。VPS 的密码文件和 ACL 文件逐字节恢复，Mosquitto 重载后为 active，临时账号、ACL 规则和脚本已删除。VPS 在 16:25:53 记录设备以原 SN 作为 Client ID 和 Username 重新登录。最终围栏回读 8 条记录 CRC 和 SHA-256 均与测试前一致，`set_ver=129` 记录两次成功 patch。

恢复证据为 `n3d-first-image.log`、`n3d-second-image.log`、`n3d-second-ota.log`、`n3d-second-boot.log`、`final-console.log`、`final-host-network.log`、`vps-restore-original.log`、`vps-original-sn-final.log`、`final-fence-readback.jsonl`、`final-fence-compare.log`。本轮只新增此报告，固件源码、远端分支和合并状态保持原样。

证据脱敏检查通过，原始 MQTT 记录及临时口令已从内存临时目录删除，VPS 和围栏容器的测试辅助文件已清理。证据 `redaction-validation.log`、`private-cleanup.log`、`vps-final-cleanup.log`、`final-frozen.log`。

## mqtt_cfg -100

本节证据在 `/tmp/opencode/hil-n3d-mqtt-cfg/`。采集镜像在独立源码副本构建，记录 MQTT/TLS 的 UART 命令、AT 终结行、QMT URC 和状态机，CONNECT 参数采集时脱敏。原 N3d 的 166 B MQTT 记录已在旧版对照前备份。

| 对照 | 实测 | 证据 |
| --- | --- | --- |
| N3d `5936e39` | 首次按约 1 s 间隔写入平台身份，离线发布等待超时后仍正常发送 `QMTCLOSE` 并上线。随后按 1.14 s 间隔写回 SN 身份和原口令，稳定复现卡死。 | `n3d-trace-console-sequence.log`、`n3d-trace-sn-1.14.log` |
| main `f45ee02` | 单独修改发布间隔后恢复在线。按 1.14 s 间隔修改发布间隔、临时改主机和写回原主机，复现相同的关闭超时、`recv/mode ERROR` 和持续退避，确认属于 N3d 之前的故障。 | `main-single-setting.log`、`main-trace-fast-setting.log` |

N3d 转录的关键时序为设备 uptime 48.675 s 发送离线 `QMTPUBEX`，随后第二次配置写入进入下一轮去抖。48.804 s 离线发布等待超时，状态机进入 `kClose`。发布 URC `+QMTPUBEX: 2,16,0` 在 48.943 s 到达。49.096 s 触发原 400 ms 关闭预算，状态仍为 `kClose` 且 `opened=1 connected=1`，线路上没有发出 `QMTCLOSE` 或 `QMTDISC`，窗口内也没有 `QMTSTAT` 表明旧会话已关闭。

去抖挡住了旧会话的关闭命令，预算到期后 ESP32 清除了本地会话标记，EC600U 仍保留槽 2。随后 TLS 设置以及 `ssl`、`pdpcid`、`version`、`session` 都收到 `OK`。第一条失败命令为 51.082 s 的 `AT+QMTCFG="recv/mode",2,1,1`，51.094 s 模组回复裸 `ERROR`。此时固件的 `opened=0 connected=0`，所以旧失败路径只退避、不清槽。写回原口令和重新尝试都在发出下一条 CONNECT 之前重遇同一错误，重试升至 6 档。上一轮软件重启使台架重新上线。本轮尝试开发控制台直发关闭命令，现有白名单拒绝了请求。证据 `n3d-trace-sn-1.14.log`、`n3d-trace-manual-close-recovery.log` 和上一轮 `web-ui-sn-after-reboot.log`。

修复让配置去抖期间继续结算旧连接的关闭，运行期重配沿用各命令的 AT 和 URC 超时。400 ms 整体关闭预算仍用于停用和关机。任一 QMTCFG 阶段失败时先尝试 `QMTCLOSE=2` 清理残留槽，再退避并保留最初诊断。新增两条转录测试，分别模拟连续配置写入期间离线发布超时及关闭 URC 延迟、`recv/mode` 返回 `ERROR` 并验证清槽后重连。修复前两条失败，修复后 MQTT 用例 22/22。

修复本地提交 `e1e59b7`。两个采集镜像 SHA-256 分别为 N3d `d5f90d91a922220bd3d1bf02710a8abbc4bcfafe1e623225250e12a88d1865a4` 和 main `7778c3d0f3d368037c69f1413e3408e1de6d7a5addea9dd1446d7cb966a115b7`。最终未插桩 VPS CA 镜像为 `RTK_main/builds/hil-n3d-fix/rtk_main.bin`，1,677,120 B，SHA-256 `69adfe4184598f7da788bde5fc3b794b5e5b9244264b94480e496f89c137ccf1`。

| 检查 | 结果 | 证据 |
| --- | --- | --- |
| 主机和静态门禁 | PASS。两种配置各 15 套、385/385 CTest。ASan/UBSan 保留泄漏检测，`UBSAN_OPTIONS=halt_on_error=1`。格式、文档及固件堆门禁通过。 | `host-gates.log`、`host-G2*.log`、`unit-red.log`、`unit-green.log`、`g7b.log` |
| Web | PASS。类型检查及构建通过，19 个文件 176/176，含本机 WebSocket 集成。 | `web-typecheck.log`、`web-test.log` |
| ESP32 与冻结清单 | PASS。未插桩 VPS CA 固件编译、链接 0 条 `warning:`，全新配置仍有与首轮同类的 10 条 CMake 告警。168/168 冻结文件通过。 | `fixed-idf.log`、`fixed-sha256.log`、`frozen-final.log` |
| 未插桩 10 轮重配 | PASS 10/10。每轮以 1.14 s 间隔连续设置三项凭据，交替使用平台身份和 SN。每轮自动上线，连接计数 1→11，uptime 13.865→83.947 s。压力测试后 kLink/kNet 最小余量 768/720 B。 | `fixed-stress-summary.tsv`、`round-*-writes.log`、`round-*-online.log`、`fixed-stress-start.log`、`fixed-stress-end.log` |
| ①② SN 和平台身份 | PASS。166 B 记录重新配置后原 SN 上线及 0x33 读取通过。SPP 0x33 配置平台身份及口令，查询身份一致、密码全零。一笔围栏 get 首发成功、CRC 和哈希与基线一致。改单项 Client ID 和短暂修改主机再写回，均自动上线。 | `fixed-original-online.log`、`fixed-sn-0x33.log`、`fixed-platform-0x33.log`、`fixed-platform-readback-0x33.log`、`fixed-fence-get.jsonl`、`fixed-single-online.log`、`fixed-host-online.log` |
| ③ 错误口令 | PASS。0x33 只改口令后报 `conn:5` 并退避，写回正确测试口令后恢复上线。 | `fixed-wrong-password-console.log`、`fixed-correct-password-console.log` |
| ⑤ 同 Client ID | PASS。第二客户端上线后 broker 踢掉设备连接，约 2.08 s 后设备重连并踢掉第二客户端，设备连接计数 14→15。 | `vps-duplicate.log`、`duplicate-client.jsonl`、`duplicate-before-console.log`、`duplicate-latest-console.log` |
| Web 一次保存三项凭据 | PASS。实际页面清空 Client ID 和 Username、同时填回原口令，三条写入均获 ACK。页面刷新仍为空，broker 在第二次 OTA 重启前确认原 SN 登录，未手动重启 MQTT 或设备来恢复此轮重配。 | `fixed-web-batch.jsonl`、`fixed-web-after.jsonl`、`fixed-web-broker.log` |

### 修复后台架恢复

设备与 VPS 恢复 PASS。最终未插桩修复镜像先后经 Wi-Fi OTA 写入 `app0`、`app1`，两次均返回 HTTP 200 且上传镜像 SHA-256 相同。最终从 `app1` 运行，两槽均 `valid`，无线模式 `bt`，配对窗口关闭。Broker 为原地址、TLS 1.2、内置 CA 和 5 s 发布间隔，两项身份字段为空，原口令恢复，设备以 SN 上线、`pub_ok=16`、`rx_dropped=0`，最终 kLink/kNet 余量为 2208/720 B。VPS 密码及 ACL 文件逐字节恢复，重载后 Mosquitto 为 active、临时账号及文件已清除，并记录原 SN 的新登录。围栏 8 条记录的版本、CRC 和 SHA-256 与本轮开始前一致，`set_ver=129`。

主机 `wlan0` 保持原连接，`wlan1` 已退出目标 SoftAP。初始的另一台 P2 热点 `P2-1825L0001` 重连超时，最后扫描不可见，`wlan1` 为空闲断开。设备本身已恢复至 `bt`。

恢复证据 `fixed-slot1-image.log`、`fixed-slot2-image.log`、`fixed-slot1-ota.log`、`fixed-slot2-ota.log`、`final-ota-boot.log`、`final-console.log`、`vps-restore-original.log`、`vps-final-cleanup.log`、`vps-original-sn-final.log`、`final-fence-readback.jsonl`、`final-fence-compare.log`、`final-host-restoration-retry.log`。

160 份证据与报告通过脱敏检查，私有内存目录中的原始 NVS 记录和测试口令已删除。证据 `redaction-validation.log`、`private-cleanup.log`。

FINISHED
