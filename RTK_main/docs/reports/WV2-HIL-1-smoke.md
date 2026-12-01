# WV2-HIL-1 真机冒烟（V2 前端 7993b69）

日期 2026-12-01。设备：整机 P2 v1.41（SN 1826M0056，CM680，4G SIM），控制台 `/dev/ttyUSB0`，无 EN/BOOT，
固件仅经 Wi-Fi OTA 更新。主机经 SoftAP 192.168.10.12 接入。未执行恢复出厂、回滚、擦除。

## 1. 升级路径

| 步骤 | 结果 |
|---|---|
| V1 固件（app0）下 `curl POST /ota` 上传 `builds/WV2-P4-cut/rtk_main.bin`（1,722,480 B） | 200，15.9 s，`reboot_ms:1500` |
| 重启后 | app1 `pending_verify` → 自动确认 `valid`，radio=bt |
| V2 界面上传截断镜像（前 64 KiB） | 头校验通过并提示同版本；设备回 400 `validate`；界面显示 Failed；**仅 1 次 POST，无自动重发** |
| V2 界面上传完整镜像 | 1 次 POST 200；界面 Accepted → Rebooting，并提示 Wi-Fi 将关闭；设备 app0 确认 `valid`，回到 BT 模式 |

注：两个槽现在都是 V2 固件（V3.1.0 同版本号），设备上已无 V1 前端。
HTTP 408（上传超时/停滞）路径未在真机触发，Chromium 在复用连接上重发的风险仍为 NOT VERIFIED。

## 2. 性能（`tools/hil/web_load.py`，20 次首页 + 120 s status + 20 次 set ACK）

| 指标 | V1 | V2 |
|---|---|---|
| 首页 gzip 传输 | 23,293 B | 50,562 B |
| 首页加载 中位 / P90 | 31.0 / 43.8 ms | 93.1 / 104.4 ms |
| status 120 s：缺帧 / 最大间隔 | 0 / 1,111 ms | 0 / 1,120 ms |
| set ACK 中位 / P90 | 72.8 / 91.5 ms | 73.9 / 86.3 ms |
| Wi-Fi 模式堆 free / min（控制台） | 81.8 / 65.1 KB | 81.9 / 63.1 KB |

浏览器打开到 Connected：桌面 175 ms，手机视口 160 ms。

## 3. 功能巡检（Chromium，1440×900 与 390×844）

- 10 个页面全部打开：0 个 JS 错误，0 个失败请求，每个视口仅 1 条 WS。
- GGA 门控最少卫星 8→9→8：ACK ok，config 广播回显正确。
- NTRIP 源表：`cmd ntrip.table` 成功，返回挂载点列表，界面显示选择框。
- 300 s 页面循环（9 页 × 10 s）：设备 heap_free 82.8–83.0 KB、heap_min 64,708 B 不变、largest ≥ 77,824 B；
  DOM 节点随页面回到相同值（Overview 358、Output 961），JS heap 1.8–2.7 MB 无增长趋势。

## 4. 发现的问题（待修）

1. 页面加载时 `cmd gnss.catalog` 发送两次（id 1 与 2），每次 config 回显后又各查一次；功能正确但多余。
2. NTRIP 源表区在 4G ready 且 streaming 时仍显示 “Save host/port & wait for 4G ready.”。
3. 手机视口整页截图时底部导航覆盖在页面中部（仅 fullPage 截图现象，需人工确认真机滚动是否正常）。

截图与原始数据：`builds/web-artifacts/hil/`（含真实 NTRIP 用户名，不入库、不外发）。
