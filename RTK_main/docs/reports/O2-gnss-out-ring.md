# O2 GNSS 多读者输出环与蓝牙直接拉取

在 `feat/o2-gnss-ring` 实施 ADR-0023 G3–G6 和 ADR-0011 R1。固件对照使用 `f13b260`，门禁基线使用 `60b2218`。目标为 ESP32 / ESP-IDF 6.1。

## 数据路径

- `components/app_fw/include/fw/PriorityFanoutRing.hpp` 提供外供存储的单写、多读者模板，沿用 `FanoutLease` 和 `FanoutView`。GNSS 环为 4,096 B，3 B 头，最多四个读者。满时先找足够容纳新记录的最小落后读者区间，尽量保留其他读者可读的数据，按报文优先级回收，GGA 最后淘汰。租约保护中的字节保持稳定，无法回收足够空间时拒收整条。写入成功后才在锁外通知命中掩码的读者，超 4,093 B 的记录整条拒收并计 `oversizeDrop`。
- `GnssModuleFrames.cpp` 将接收机原句交给环做订阅并集判断。PHONE 读者用接收机已应用的输出周期 `Pm` 和会话周期 `Ps` 过滤，`Ps <= Pm` 按模块周期放行，`Ps > Pm` 在离上次发送至少 `Ps - Pm/2` 时放行。周期与 GGA 质量门跳过均计入读者统计。显式快速订阅回 `01 01`，关闭或不支持的类型回 `02 02`。0x05 保留支持时原有的普通查询与非快速订阅回执。
- `SppServerTx.c` 在回复及 PUSH 优先调度后，直接请 PHONE 回调将记录拷到 1,024 B 的 merge 缓冲。发送首块前检查整条所需的在途额度，额度不足时取消租约并等待写完成或下次唤醒。额度足够时由同一 worker 连续提交全部分块，最多四个在途。SDK 提交失败沿用关闭受影响会话的处理。长记录在陆续复制各块期间保持租约，SDK 投递在驱动锁和环锁之外，投递等待可能延长长记录的 pin 时间。基站 RTCM 从独立的原有 `BaseRtcmRing` 走同一 worker 拉取入口。
- `0x21` 恢复 GnssService 的默认路由。查询和订阅均输出接收机原句。内部精度快照改为 `gnssAccuracy`，通过 `kBestPos` 或 `kGst` 标注来源。OLED 定位快照仍按 BESTPOS 优先、GST 回退。
- `sys bufs` 显示环总水位和每个读者的 `lag/overwritten/skipped/hwm`。SPP 显示拉取轮数、提交字节数及分块记录数。拉取轮数包括无数据及额度不足的探测。读者计数按会话槽的登记周期累计，`sys bufs reset` 复位诊断窗口。

## 冻结文件

| 文件 | 修改理由 |
| --- | --- |
| `components/spp_server/include/SppServer.h` | 公开 PHONE 拉取回调、登记和唤醒接口，移除 stream 环容量与预留接口。已更新 `docs/frozen.sha256` 中该文件的哈希。 |

## ELF 与 BootArena

基线和 O2 分别使用独立的 DEV 与 Production sdkconfig。段大小来自 `xtensa-esp-elf-size -A`。

| 段或产物，单位 B | DEV 基线 → O2（变化） | Production 基线 → O2（变化） |
| --- | ---: | ---: |
| `.dram0.data` | 53,019 → 53,467 (+448) | 52,635 → 53,083 (+448) |
| `.dram0.bss` | 45,704 → 45,192 (-512) | 45,672 → 45,160 (-512) |
| 静态 DRAM 小计 | 98,723 → 98,659 (-64) | 98,307 → 98,243 (-64) |
| IRAM vectors + text | 116,139 → 116,139 (0) | 116,139 → 116,139 (0) |
| `.flash.rodata` | 287,244 → 287,244 (0) | 268,764 → 268,764 (0) |
| `.flash.text` | 1,225,448 → 1,225,180 (-268) | 1,188,968 → 1,188,976 (+8) |
| `rtk_main.bin` | 1,682,272 → 1,682,464 (+192) | 1,626,928 → 1,627,392 (+464) |

| BootArena 项 | 基线 | O2 | 变化 |
| --- | ---: | ---: | ---: |
| PHONE stream 申请 | 4,096 B | 0 B | −4,096 B |
| Bluetooth 启动主机台账，Trace 开 | 41,536 B / 16 块 | 37,440 B / 15 块 | −4,096 B |
| Bluetooth 启动主机台账，Trace 关 | 32,832 B / 13 块 | 28,736 B / 12 块 | −4,096 B |
| P2 BT + 4G DEV，按目标配置计算 | 50,988 B / 20 块 | 46,892 B / 19 块 | −4,096 B |

主机台账取 `boot_alloc_on` 和 `boot_alloc_trace_off` 的 requested 数据，P2 目标小计基于 M1d2 同硬件台账扣除删除的申请。实际整机堆低水位待 HIL 采集。

## 栈

`spp_worker` 保留 2,048 B。任务卡给出的 M1d 栈低水位余量为 1,568 B。用两档目标编译数据库相同的优化参数加 `-fstack-usage` 复编，得到以下函数帧大小。

| 函数帧 | DEV 基线 → O2 | Production 基线 → O2 |
| --- | ---: | ---: |
| `spp_server_worker` | 48 → 48 B | 32 → 32 B |
| `spp_server_worker_submit`，含内联拉取调度 | 112 → 192 B | 128 → 192 B |
| `onPhonePull` | 新增 112 B | 新增 112 B |
| 环租约结束函数 | 新增 32 B | 新增 32 B |

按上述本地帧叠加，回调路径相对基线 worker 和提交函数增加约 224 B（DEV）和 208 B（Production）。SDK 发送在回调返回后执行。估算用于保留当前栈配额，整条调用链的动态余量由调度方在长帧、0x11 及重连负载下实测。link 保留 3,584 B，建议 HIL 验证协议和 RTCM 并发时的最低余量，再评估下调。编译器数据保存在 `builds/o2-stack/`。

## 本地验证

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `tools/ci/run_gates.sh --base 60b2218 --prefix o2` | **PASS** | 46 通过，0 失败。15 套普通和 15 套 ASan/UBSan 主机门禁通过。组合根 232 项，SPP 主机套件 47 项。 |
| `idf.py -B builds/o2-idf -DSDKCONFIG=builds/o2-idf/sdkconfig build` | **PASS** | DEV。完整门禁也构建七种主镜像及 ESP32、ESP32-C3 纯组件工程，编译告警门禁通过。 |
| Production 构建 | **PASS** | 门禁用 `builds/o2-production/sdkconfig` 和 `sdkconfig.defaults;configs/production.defaults` 构建。两档生成配置均已移除 GST 改写选项。 |
| 冻结哈希、clang-format、Doxygen、clang-tidy、运行期堆白名单、NONE + Wi-Fi CLI 隔离 | **PASS** | Doxygen 检查 489 个改动函数，clang-tidy 覆盖 174 个文件，均为 0 条发现。 |
| `boot_alloc_on`、`boot_alloc_trace_off`、`xtensa-esp-elf-size -A`、栈用量复编 | **PASS** | 基线主机台账在 `builds/o2-boot-baseline-ctest.log`，段表在各构建目录的 `elf-sections.txt`。 |
| 沙箱内首轮门禁 | **FAIL** | LeakSanitizer 无法附加测试进程。将完整门禁在沙箱外复跑，保留原 sanitizer 参数。 |

主机回归覆盖慢读者裁剪、快读者继续读取、GGA 优先保留、锁外按掩码通知、超限整条丢弃、三种周期关系及半周期边界、信用不足时零字节发送、长帧连续分块、应答优先与解绑，以及 0x21 GST 原句。最终门禁日志见 `builds/o2-gates-final.log` 和 `builds/o2-logs/`。

## 调度方 HIL 复测

HIL、上板、OTA 与串口操作均为 **NOT_RUN**。同一次冷启动顺序执行 A、B、C1、C2，再执行 Nav 源表阶段。各阶段先保存 `sys heap`、`sys tasks`、`sys bufs`，DEV 保存后用 `sys bufs reset` 开启下一窗口。记录固件哈希、内存最低值及 SPP worker 和 link 剩余栈字节。

| 阶段 | 操作与附加命令 |
| --- | --- |
| A | BT 模式冷启动且手机未连接。执行 `sys info`、`sys boot` 并记录自动拨号状态。 |
| B | 等待 4G PDP 成功且 NTRIP 稳定流送，执行 `net status` 和 `ntrip status`。 |
| C1 | 用 Nav 打开卫星页运行 10 分钟，记录 0x0A 查询与 `heap.phases`。 |
| C2 | 断开 Nav，连接 Survey App 并按默认推送运行 10 分钟。执行 `gnss rate 10`、`gnss rate 20`，从 App 显式订阅 SATSINFOA、HEADINGA，执行 `gnss out show`。使用手机 RTCM 来源验证 Survey，并用 `status rtcm` 记录管道统计。 |
| Nav 源表 | 恢复 4G NTRIP 来源，连接 Nav 并打开卫星页，触发 0x11 源表查询。执行 `status link`、`status rtcm`、`ntrip status`，复测源表、卫星页与 0x21 原句。结束后恢复现场配置。 |

Survey 和 Nav 两场景的历史最低内部堆均须达到 40,960 B，全部 `drops/no_space` 为 0，App 显示和订阅行为通过回归。同步核对新读者水位、覆盖与分块计数，记录降采样导致的预期 `skipped`。

O2-FINISHED
