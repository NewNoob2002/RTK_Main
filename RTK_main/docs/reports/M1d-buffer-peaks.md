# M1d 缓冲峰值与堆低水位相位

分支 `feat/m1d-peaks`，固件对照 `24568e0`，门禁基线 `60b2218`。ESP32 使用 ESP-IDF v6.1 独立 sdkconfig。DEV 和 Production 均可执行 `sys bufs`，DEV 另有 `sys bufs reset`。HIL、OTA、烧录及串口均为 **NOT_RUN**。

## 1. 计数器与更新路径

| 位置 | 执行上下文 | 计数与代价 |
| --- | --- | --- |
| SppServerRx、SppServerSession、BtLinkModule | BTC、kLink | 每物理槽的 PROBE、PHONE、ALARM 占用峰值、最大 SDK DATA_IND、满丢事件。BTC 在原锁内比较和赋值。槽复用时结转原丢弃计数，现有 kLink RX 快照同步角色。识别轮结束前到达的字节可能归入 PROBE。 |
| SppServerTxRing、SppServerTx | kLink、SPP worker | 三个 TX 环各自记录已用加预留高水位、最大成功预留和空间不足拒绝数。merge 记录最大提交和全局、每槽在途峰值。原锁内比较及至多四项描述符扫描。 |
| GnssAppRing、GnssOutput | kIo 写、kLink 读 | App 环记录各类型最大合法入环请求及超限丢弃，复用已有 HWM 和覆盖计数，另记录满丢。唯一读者的 lag 等于环内未读字节，含三字节记录头。最新缓存记录各类最大有效长度及现有超限计数。均在原锁内更新。 |
| Demux、内置解码器、GnssModule | kIo | 输入累计后、回放前记录工作区实际占用。回调归档 NMEA、UnicoreHash、UnicoreBin、UBX、RTCM3、BESTPOSB 完整帧长。计入工作区超长、解码器提前拒绝的超长及已有重同步增量。单写者整数统计和 32 位无锁原子。 |
| RtcmPipe、NtripRtcmPeak、NetModule | kLink、kNet 写，kIo 读 | 对成功写入按来源归档共享管道总占用，通道原锁内记录最大写入长度及容量失败。手机提交完整 RTCM3 帧。NTRIP 在 kNet 对已接纳块连续计算 CRC24Q，测量跨块完整帧长。块被拒绝或重连时清理半帧。两个来源的占用峰值不可相加。 |
| BaseRtcmRing | kIo 写、kLink 读 | 原锁内比较占用及最大帧长，复用累计丢帧数。 |
| Trace、Tlog | 原有生产者、trace_out | 原环锁内复用占用峰值和满丢计数，文本环增加含头单条记录最大值。trace 环满时丢新，覆盖计数为 0。Production 默认将两环显示为 disabled。 |
| GnssModule、NetModule | kIo、kNet | 在 UART 读取点查询 `uart_get_buffered_data_len`，分别累计看到的 FIFO overflow 和 RX buffer full。4G 使用原驱动队列，GNSS 启动时安装 8 项驱动事件队列，读取轮非阻塞排空。安装失败且驱动尚未就绪时退回原参数。 |

UART、SPP RX 和共享 RTCM 管道在并发消费下可能漏掉两次观测之间的占用峰值。队列满及 4G 既有队列复位会限制溢出事件计数的可见性。各模块复位独立完成，复位并发的样本可能进入相邻窗口。诊断复位保留缓冲内容及协议状态。输出逐行格式化，单行低于控制台 256 B 限制，现有命令框架给出末行 `OK` 或 `ERR`。

## 2. 堆低水位与采样局限

数据中心就绪时同步做首次采样。此后使用已有双核 FreeRTOS Idle hook，两核共享 50 ms 节拍。创新低时记录 uptime、free、largest、SPP 会话角色及在途数、4G/NTRIP 阶段、GNSS 状态、频率、输出掩码。只保留最近四次。双核同时持续忙碌时不能保证 100 ms 上界，实际负载下的采样间隔和 Idle 栈余量待 HIL。IDF 的 min 可能汇总不同分区在不同时刻的历史最低值。同一个采样间隔内多次创新低，只能观测最后读到的低点，其他值是采样时快照。模块发布槽也存在时差，例如 GNSS 常规发布周期为 500 ms，状态切换时提前发布。复位相位窗口以当时的 IDF 历史 min 为基准。

## 3. ELF 内存对照

静态 DRAM 取 `.dram0.data + .dram0.bss`。IRAM 取 `.iram0.vectors + .iram0.text`。GNSS 启动时申请诊断事件队列，位于 BootArena 之外。ELF DWARF 显示队列控制块 84 B、每项 12 B，按 IDF 两次申请合计 **180 B**，另有对齐及堆元数据。BootArena 申请量增加 **0 B**，其中 `sizeof(NetBlock)` 两版均为 3820 B。GNSS UART RX/TX 缓冲和任务栈配额沿用基线。

| 档位 | DRAM data 基线 → M1d | DRAM bss 基线 → M1d | 静态 DRAM 增量 | IRAM 基线 → M1d |
| --- | ---: | ---: | ---: | ---: |
| DEV | 52,731 → 53,003 B | 45,608 → 45,704 B | **+368 B** | 116,139 → 116,139 B |
| Production | 52,363 → 52,635 B | 45,600 → 45,672 B | **+344 B** | 116,139 → 116,139 B |

## 4. HIL 命令清单

调度方在同一次冷启动内按 A → D 执行。每阶段依次运行 `sys heap`、`sys tasks`、`sys bufs`，先保存原始结果，再执行 `sys bufs reset`。记录镜像哈希和精确字节。Production 对照使用前三个只读命令。

| 阶段 | 操作及额外命令 |
| --- | --- |
| A | 蓝牙模式冷启动且没有手机，执行 `sys info`、`sys boot`。记录自动拨号是否已启动。 |
| B | 等待 4G PDP 成功且 NTRIP 连续流送，执行 `net status`、`ntrip status`。 |
| C1 | Nav 连接卫星页 10 min，记录一次 0x0A 查询。 |
| C2 | 断开 Nav，连接 Survey App 并以默认推送运行 10 min。期间执行 `gnss rate 10`、`gnss rate 20`，从 App 显式订阅 SATSINFOA 和 HEADINGA。执行 `gnss out show` 核对输出状态。 |
| D | 保持手机连接，接入报警器并重复重连，从手机触发 0x11 源表查询。执行 `config set rtcm.source phone` 与 `config set rtcm.source ntrip` 切换来源，采集 `status link`、`status rtcm`、`ntrip status`，最后恢复现场原来源配置。 |

## 5. 模拟输出节选

```text
spp.rx.0 cap=4096 hwm=900 max_ind=512 drops=0 role=PHONE probe=512 phone=900 alarm=0
spp.tx.reply.0 cap=2048 hwm=1048 max_reserve=1048 no_space=0
spp.rx.1 cap=4096 hwm=80 max_ind=80 drops=0 role=ALARM probe=40 phone=0 alarm=80
spp.tx.reply.1 cap=2048 hwm=1048 max_reserve=1048 no_space=0
spp.tx.stream.phone cap=4096 hwm=1600 max_reserve=780 no_space=1
spp.tx.merge cap=1024 max_submit=1024 inflight_cap=4 inflight=1 peak=4 slot0=4 slot1=1
gnss.app_ring cap=4096 hwm=783 lag.0=783 full=0 overwritten=0
gnss.latest cap=1536 slot=256
  SATSINFOA app_max=780 app_oversize=0
  SATSINFOA latest_max=780 latest_oversize=0 query_oversize=0
gnss.demux cap=4096 hwm=780 oversize=0 resync=1
  UnicoreHash max_frame=780
rtcm.pipe.phone cap=4096 shared_hwm=512 max_write=290 max_frame=290 capacity_drops=0
rtcm.pipe.ntrip cap=4096 shared_hwm=920 max_write=128 max_frame=308 capacity_drops=0
BaseRtcmRing cap=4096 hwm=0 max_frame=0 drops=0
uart.gnss cap=2048 hwm=540 fifo_ovf=0 buffer_full=0
uart.4g cap=2048 hwm=1024 fifo_ovf=0 buffer_full=0
trace.ring cap_events=128 hwm_events=48 record_bytes=16 full_drops=0 overwritten=0
log.ring cap=2048 hwm=308 max_record=142 full_drops=0
heap.phases count=1 sample_ms=50
  ms=16250 min=32400 free=36040 largest=34816 spp=2 roles=PHONE,ALARM inflight=1 4g=7 ntrip=3 gnss=4 hz=10 applied=3f
OK
```

## 6. 验证

- `cmake --build builds/m1d-host-focused --target buffer_peaks_check` 与 `ctest --test-dir builds/m1d-host-focused -R '^buffer_peaks_check$' --output-on-failure` **PASS**。覆盖峰值更新、复位、角色和解码器归档、NTRIP 跨块 CRC 与相位环四条覆盖。
- 新回归用例在 `24568e0` **FAIL（预期）**，基线缺少诊断入口。日志位于 `builds/m1d-work/baseline-host-red.log`。
- `sha256sum -c --quiet docs/frozen.sha256`、`git diff --check` **PASS**。
- ELF 对照使用 `idf.py -B builds/<名称> -DSDKCONFIG=<独立 sdkconfig> build` 和 `xtensa-esp-elf-size -A`。工作站已核实的 SDK v6.1 位于 `~/esp/esp-idf`，Python 环境使用任务卡的 `IDF_PYTHON_ENV_PATH`。
- HIL **NOT_RUN**。实测采样间隔、UART 事件覆盖和堆低水位归因待调度方采集。

`tools/ci/run_gates.sh --base 60b2218 --prefix m1d` 最终退出 0，**46 PASS / 0 FAIL**。15 套普通和 15 套 ASan/UBSan 主机门禁通过，主机组合根各 232 项。7 个主镜像配置与 ESP32、ESP32-C3 纯组件构建均为 0 warning。clang-tidy 检查 176 个文件，0 条发现，Doxygen 检查 446 个改动函数，0 个不合格。运行期堆白名单、NONE + Wi-Fi CLI 隔离及 `idf.py -B builds/m1d-idf size` 均为 **PASS**。

完整门禁日志位于 `builds/m1d-work/gates.log` 和 `builds/m1d-logs/`。首次沙箱内执行的 15 项 sanitizer 均因 LeakSanitizer 线程附加失败而 **FAIL**。完整门禁在沙箱外复跑，保留原 sanitizer 参数。函数文档门禁使用本机已缓存的 lizard 1.26.1。

M1d-FINISHED
