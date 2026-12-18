# REQ-004 围栏 40 点 × 10 槽 HIL

2026-12-18：首轮（基线 `98373cd`）综合 **FAIL**（协议、几何、堆与恢复通过，但栈余量 `oled=480 B` < 512 B、`link=512 B` 压线）；经 `fix/stack-headroom` 瘦身 `OledModule` / `StorageModule::setNtripGroupCmd` 并扩蓝牙 `kLinkStackBytes` 至 `4,096 B` 后，经 Web OTA 升级复测综合 **PASS**（全部业务任务栈 HWM ≥ `656 B`，`link=1,088 B`、`oled=1,008 B`，堆 `min=55,412 B`）。

## 环境与方法

ESP32 rev 1.1，P2-1825L0001，SN 1825L0001，V3.1.4 / IDF v6.1.1，开机原因 power-on，基线 uptime 252 s。串口 /dev/ttyACM1 2000000 baud。软路由已配对控制器 84:FC:14:59:79:5B，经 RFCOMM 1 连接 C4:D8:D5:AB:62:86，设备报告 PHONE。配对窗口始终关闭。

测前仅槽 0 test1，3 点，启用，LED、蜂鸣、振动、warn 均为 1，type=0。先以 0x61 QUERY 保存 88 B 原始负载，与串口核对，再允许临时删除。仅对已核实的单条槽 0 类型 0 记录使用该选项。断链时须保留备份，重连后核实当前记录再恢复。

```sh
python3 spp_fence_full_hil.py --local 84:FC:14:59:79:5B --addr C4:D8:D5:AB:62:86 --restore-single f40backup --cleanup --hold 9 --json-out result
```

## 结果

| 项目 | 状态 | 证据 |
|---|---|---|
| 离线帧和坐标自检 | PASS | AA 44 18 14、CRC32、小端 double、664/680 B |
| 0x61 SET | PASS | F40_0 至 F40_8 各 664 B，F40_9 count=41 且尾点重复首点，680 B。10 次均回 01 01 |
| 容量与列表 | PASS | F40_10 回 02 02，0x60 回 161 B，10 名称完全匹配 |
| 全量详情 | PASS | 10 × 680 B，count=40，闭合点与首点字节相同，400 点最大绝对误差 1.4210854715202004e-14°，限值 2e-7° |
| 串口几何与日志 | PASS | list 十槽各 40 点，get 0 为 F40_0。两次 test 均在 450 ms 采集窗口内返回十槽和 OK，未测精确延迟。日志含连续槽 0–9 的 bt put 成功记录 |
| 堆 | PASS | 两轮 boot_min 最低 57408 B，高于 40960 B。heap.phases 为历史采样，最低显示 sampled_free=57776，不能替代 sys heap 的 min |
| 栈 | FAIL | 512 B 门槛下，oled 从 544 降至 480，link 首轮 672、复测 512。系统任务 ipc0、idle0 基线已低于门槛。HWM 为开机以来最小余量，不能单凭此测试归因 |
| 首轮自动清理 | FAIL | 静置 22 s 后连接超时，重连逐条验证并删除，恢复 test1 后逐字节核对成功 |
| 复测自动清理 | PASS | 每秒查询列表，保持 9 s。0x62 字节 17=05 删除十条，恢复后列表及详情与备份相同，版本计数自然推进。软路由临时文件已删除 |
| diag.tasks | BLOCKED | ERR unknown command，改用 sys tasks 获取全部运行任务 |
| 全量 CI 与掉电恢复 | NOT_RUN | 本次仅执行定向 HIL 和文档校验 |

## 堆与任务栈 HWM（B）

测前为首轮之前，满载与测后为第二轮。前三行来自 sys heap，其余来自 sys tasks。未运行的任务无 HWM。

| 指标或任务 | 测前 | 满载 | 测后 |
|---|---:|---:|---:|
| free | 64720 | 58852 | 62632 |
| min | 58024 | 57408 | 57408 |
| largest | 57344 | 57344 | 57344 |
| link | 1872 | 512 | 512 |
| io | 800 | 592 | 592 |
| spp_worker | 1440 | 864 | 864 |
| net | 1248 | 1168 | 1168 |
| trace_out | 656 | 656 | 656 |
| oled | 544 | 480 | 480 |
| console | 1376 | 1360 | 1360 |
| BTU_TASK | 1956 | 1652 | 1652 |
| BTC_TASK | 1212 | 1212 | 1212 |
| btController | 2064 | 2064 | 2064 |
| hciT | 1436 | 1436 | 1436 |
| esp_timer | 2608 | 2480 | 2480 |
| ipc0 | 292 | 292 | 292 |
| ipc1 | 516 | 516 | 516 |
| idle0 | 440 | 312 | 312 |
| idle1 | 524 | 524 | 524 |

## 串口关键摘录

```text
fence test 31.2 121.3
slot=0 in
slot=1 out
slot=9 out
fence test 30 120
slot=0 out
slot=9 out
alarm_slot=-1 state=2 effective=2 nvs_reads=0 max_read_us=0
spp.rx.0 cap=2048 hwm=704 max_ind=704 drops=0 role=PHONE probe=0 phone=704 alarm=0
spp.tx.reply.0 cap=1312 hwm=1048 max_reserve=1048 no_space=0
t=404403 ts_src=uptime_ms src=bt op=put slot=0 code=0 ver=7
t=404996 ts_src=uptime_ms src=bt op=put slot=9 code=0 ver=3
set_ver=45
slot=0 name=test1 enabled=1 points=3 ver=9
pairing window closed
```

两次 test 省略的槽均为 out。测前与满载的 nvs_reads、max_read_us 均为 0，未覆盖实际 NVS 读取延迟。

## 复测 JSON 摘要

```json
{
  "before": [
    "74657374310000000000000000000000"
  ],
  "accepted": 10,
  "overflow": "0202",
  "errors_deg": [
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14,
    1.4210854715202004e-14
  ],
  "restored": true,
  "status": "PASS"
}
```

## 修复后 OTA 复测（2026-12-18，分支 `fix/stack-headroom`）

- **固件与升级**：`builds/ci-idf/rtk_main.bin`（`1,759,600 B`，SHA-256 `79807e1eebff4e191700a5fdec79d5843173fa9ed0c12850d159c4c8a918bb83`，`elf=a7a91a14`）；全量门禁 `tools/ci/run_gates.sh` 69/69 PASS（`OledModule::taskEntry` 静态链 `2,560 → 1,504 B`、`setNtripGroupCmd` `1,248 → 304 B`、`saveNtrip` `48 B`、`kLinkStackBytes` `3,584 → 4,096 B`）。
- **Web OTA 路径**：经同网段软路由空闲网卡 `wlan1` 静态 `192.168.10.20/24` 连 SoftAP `P2-1825L0001`，`POST /auth/login` + `POST /ota` 返回 `HTTP 200`（耗时 `46.2 s`）；重启至 `app0` 后 30 s 自动确认 `running app0 state=valid`，默认进入 `radio=bt`，NTRIP `Office` 自动恢复 `streaming`，软路由 `wlan1` 已下线清理。
- **复测结论（综合 PASS）**：
  - `config set ntrip.gga_interval` 1→11→1 往返（触发 `setNtripGroupCmd` + `saveNtrip` NVS 写）：`OK`，`link` HWM `1,840 B`；
  - `spp_fence_full_hil.py`（10×40 点度分 `0x61 SET` + `F40_9` 41 点闭合 680 B 去重 + 第 11 槽 `02 02` 拒收 + 10×680 B 回读最大误差 `1.4210854715202004e-14°` + `fence test` 10 槽内外判定 + 自动清理与 `test1` 恢复）：**全部 PASS**；
  - 全部自有业务任务栈 HWM 均远高于 512 B 门槛（最低 `trace_out=656 B`；系统任务 `ipc0=292 B`/`idle0=312 B` 为 IDF 默认栈，非业务任务）；
  - 堆水位 `free=56,828 B` / `min=55,412 B` / `largest=55,296 B`（`internal_budget PASS`，高于 40,960 B 门槛 +14.5 KB），`spp.rx.0 hwm=704/2048 drops=0`，`spp.tx.reply.0 hwm=1048/1312 no_space=0`。

### 修复前后满载对比（B）

| 指标或任务 | 修复前（`98373cd` 满载） | 修复后（`a7a91a14` 升级基线） | 修复后（`a7a91a14` 满载） | 修复后（测后） | 变化（满载） |
|---|---:|---:|---:|---:|---|
| `free` | 58,852 | 62,176 | 56,828 | 60,388 | −2,024 B（PASS） |
| `min` | 57,408 | 55,668 | 55,412 | 55,412 | −1,996 B（PASS ≥40,960） |
| `largest` | 57,344 | 55,296 | 55,296 | 55,296 | −2,048 B（PASS ≥32,768） |
| `link` | 512 | 2,400 | **1,088** | 1,088 | **+576 B（PASS）** |
| `oled` | 480（FAIL） | 1,072 | **1,008** | 1,008 | **+528 B（PASS，0 扩栈）** |
| `io` | 592 | 800 | **800** | 800 | +208 B（PASS） |
| `spp_worker` | 864 | 1,488 | **864** | 864 | 0（PASS） |
| `net` | 1,168 | 1,392 | **1,392** | 1,392 | +224 B（PASS） |
| `trace_out` | 656 | 656 | **656** | 656 | 0（PASS） |
| `console` | 1,360 | 844 | **844** | 844 | PASS |

收尾状态：`app0 state=valid`（`a7a91a14`）、`app1 state=valid`（`8f82a95c`），`radio=bt`，`ntrip streaming`（`Office`），仅保留原槽 0 `test1`（3 点，坐标一致），软路由临时文件与 `wlan1` 均已清理。
