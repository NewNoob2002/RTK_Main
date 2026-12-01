# WV2-C1 只读代码审查报告

**Verdict:** Approve with comments（0 critical, 0 high, 3 medium, 3 low）

**审查范围：** `git diff 22f7658..HEAD`（分支 `wv2/c1-corr`，HEAD `5d094f1`，20 个文件，+561 / -44）。跳过构建产物 `main/web/ui/app.js` 的逐行审查；本次为只读静态审查，未修改源码、未提交、未重新执行固件/宿主/前端测试。

---

## 重点核查结论

| 核查项 | 结论 |
| --- | --- |
| `RtcmArbiter` 新鲜度 / 时间回绕 / 并发访问 | 并发访问安全（`RtcmPipe` 所有仲裁器读写均持 `portMUX_TYPE` 短临界区，`AppData::rtcmSources` 按值拷贝）；**存在 1 项 Medium 边界缺陷**（`freshAgeMs` 对超过半周期 `> 24.85 天` 的差值一律归零判新鲜，见 #1）。 |
| `status` `corr` 组帧长是否可能超过 1,024 B | **真实固件路径不会超限**：`corr` 最大 132 B；真实最长枚举（`interrupt-wdt`/`maintenance`/`single`/`power_cycle`/`pin_required`/`connecting`/`255.255.255.255`、4 条 MAC、静态 `modelName`、39 B 可打印 `fw`）总长 **707 B**；即使 39 B `fw` 全部触发 `\u00XX` 6 倍转义也仅 **900 B**（余量 124 B）。但宿主压力测试未选用真实最长枚举（见 #4）。 |
| `caps` `corr.links` 与 `hello`/`caps` 兼容性 | **兼容无回归**：`hello.caps` 与普通 `caps` 随 `gnssEnabled` 发布 `["bt","cell"]` 或 `["bt"]`，独立蜂窝 `caps`（`cellular:true`）不重复发送；前端 `Store` 的双桶合并逻辑（`{ ...gnssCaps, ...cellularCaps }`）与旧版解码器均可兼容，不会误触 `drafts` 或设置校验。 |
| `protocol.ts` 解码对缺失 / 异常字段处理 | **健壮**：`uintValue` 严格限制 `[0, 4294967295]` 整数，`corr` 非对象时忽略且不丢帧，空对象 `{}` 保留组替换语义，`age_ms`/`drop`/`rx.*` 缺失或类型/范围非法时逐字段省略；`corr.links` 走通用 `CapDomain` 数组解码，与 `rtcm.source` 行为一致。 |
| OLED 文本宽度 | **无溢出、无重叠**：右列表区宽 `kSubListW = 82 px`（屏 `x = 42..123`），`"SRC"` 占 `x = 11..28`（18 px），值区 `minValX = 31`；常态 `right = 80`（可用 `49 px`），双击挤压 `squishInset = 2` 时 `right = 79`（可用 `48 px`）。`Font_6_8` 下 `"4G NTRIP"` 宽 **48 px**、`"BT APP"` 宽 **36 px**、`"--"` 宽 **12 px**，常态与挤压态均无需跑马灯且不侵占标签或选框。 |
| `web_mock.py` 场景一致性 | **存在 2 项 Medium、2 项 Low 问题**：`corr-none` 与 `fix="fixed"` 语义矛盾（#2）、`streaming` 未校验 `ntrip.host` 非空（#3）、`_send_status` 锁间窗口可致 `corr` 乱序覆盖基线（#5）、整数秒截断导致 `age_ms` 跳变与过期窗缩短（#6）。 |

---

## 审查发现

### Medium

1. **`RtcmAcceptance::freshAgeMs` 将超过半周期（约 24.85 天）的时间差一律判为 `0 ms` 新鲜**（`components/cellular/src/RtcmArbiter.cpp:14`，confirmed）
   - **失败场景**：某路来源在 `atMs` 通过仲裁（`valid = true, fresh = true`）后，若在 `[atMs + 5000, atMs + 2^31]` 期间未调用 `RtcmArbiter::snapshot()` 将 `fresh` 锁存为 `false`（例如作为独立纯组件被直接调用、持有已复制的 `RtcmArbiterSnapshot`、或发布任务暂停），一旦 `nowMs` 越过 `atMs + UINT32_MAX / 2U + 1U`，`elapsed = nowMs - atMs > UINT32_MAX / 2U` 会落入反向分支使 `age = 0U`（`< kRtcmNtripFreshMs`）。该过期记录会在接下来整整 24.85 天内被误判为 `age_ms = 0` 的新鲜数据，且期间调用 `snapshot(nowMs)` 也会把 `fresh` 维持为 `true`。虽然固件中 `GnssModule::poll()` 每 500 ms 调一次 `sourceStats()` 通常能在 5 s 时完成锁存，但公共头并未约定此调用周期，且半周期的负向容差远超真实跨核取时偏差。
   - **修复建议**：仅容忍小范围跨核负向偏差（如 `1000U` ms），超出新鲜窗的其余差值一律返回 `std::nullopt`：
     ```cpp
     const uint32_t elapsed = nowMs - atMs;
     if (elapsed < kRtcmNtripFreshMs) {
         return elapsed;
     }
     constexpr uint32_t kMaxClockSkewMs = 1000U;
     if ((atMs - nowMs) <= kMaxClockSkewMs) {
         return 0U;
     }
     return std::nullopt;
     ```

2. **`web_mock.py` 新增 `corr-none` 场景在零差分字节下仍下发 RTK 固定解**（`tools/web_mock/web_mock.py:93, 1043-1059`，confirmed）
   - **失败场景**：运行 `web_mock.py --scenario corr-none`（场景说明：“有蜂窝和蓝牙能力，但没有差分数据”）时，因 `corr-none` 未列入 `GNSS_FIX`，`_send_status()` 同时下发 `gnss={"state":"running",...,"fix":"fixed","hacc_mm":12}` 与 `corr={"mode":"auto","active":"none","link":"none","rx":{"ntrip":0,"phone":0},"drop":0}`。累计收到 0 字节 RTCM 却显示厘米级 RTK Fixed，与真实定位语义矛盾，会误导后续 UI 页面开发与验收。
   - **修复建议**：在 `GNSS_FIX` 中为 `"corr-none"` 指定无差分定位状态（例如 `"corr-none": ("single", 1500)`）。

3. **`web_mock.py` 判定 NTRIP 开流未检查 `ntrip.host` 非空，与固件行为不一致**（`tools/web_mock/web_mock.py:1041`，confirmed）
   - **失败场景**：在任一蜂窝场景（如 `table-ok`、`corr-none`）下，客户端将 `ntrip.host` 设为空串 `""`（`_set_cellular` 允许空串）、`ntrip.mount` 设为 `"Office"`、`ntrip.enable` 设为 `"1"`。`web_mock.py:1041` 的 `streaming` 条件只检查了 `ntrip.mount` 未检查 `ntrip.host`，因此错误地将 `cellular.ntrip` 置为 `"streaming"` 并开始累加 `corr.rx.ntrip`、`corr.active = "ntrip"`；而固件在 `main/modules/net/NetModule.cpp:1002` 明确要求 `cfg.host[0] != '\0'` 才打开连接，空 `host` 下应保持 `"idle"` 且 `corr.active = "none"`。
   - **修复建议**：在 `tools/web_mock/web_mock.py:1041` 的 `streaming` 表达式中补上 `and self.state.config.get("ntrip.host")`。

### Low

4. **`WebServerCheck` 帧长压力用例漏用真实最长枚举，且未测 P2 蜂窝版 `hello` 帧长**（`tools/main_host_check/WebServerCheck.cpp:623-628, 648-685`，confirmed）
   - **失败场景**：`testCorrectionFrames()` 对实际仅输出短静态常量的 `gnss.model` 填入了 20 个 `\x01`（转义后占 120 B），同时对四个枚举字段未使用真实最长值：`fix="float"` 比 `"single"` 短 1 B、`phase=kRegister` 比 `kPowerCycle`（`"power_cycle"`）短 3 B、`sim=kUnknown` 比 `kPinRequired`（`"pin_required"`）短 5 B、`ntrip=kIdle` 比 `kConnecting`（`"connecting"`）短 6 B（共少算 15 B）。在该用例原配置上换成真实最长枚举后帧长变为 `1,038 B > 1,024 B`，`buildStatusFrame()` 会返回 `0`（虽真实固件最长仅 `707 B` / 全控制字符 `fw` 时 `900 B`，不会触发，但当前“1,023 B / 余 1 B”的压力结论失真）。此外 `testCellularFrames()` 第 627 行调用 `buildHelloFrame()` 省略了 `cellularSupported=true`，仅校验了 `["bt"]` 的 963 B，未校验 P2 实际 `["bt","cell"]` 的 970 B。
   - **修复建议**：在 `testCorrectionFrames()` 中使用真实最长枚举（`interrupt-wdt`/`maintenance`/`single`/`power_cycle`/`pin_required`/`connecting`）+ 真实 `modelName()` + 39 B 转义 `fw` 进行预算断言；在 `testCellularFrames()` 中补充 `cellularSupported=true` 的 `buildHelloFrame` 预算校验。

5. **`web_mock.py` `_send_status()` 在 `state.lock` 与 `send_lock` 间存在竞态，可能乱序回退 `corr` 及差分基线**（`tools/web_mock/web_mock.py:1032-1042, 1090-1094`，confirmed）
   - **失败场景**：`ticker` 线程（947 行）与处理 `bt.wl.add/del` 的线程/定时器（1403、1414 行）会并发调用同一 `MockHandler._send_status()`。若线程 A 释放 `self.state.lock` 拿到旧 `corr1`（如 `rx.phone = 256`）后被抢占，线程 B 采样到 `corr2`（`rx.phone = 512`）并先持 `send_lock` 发送且写入 `self.last_corr = corr2`，随后线程 A 进入 `send_lock` 因 `corr1 != corr2` 会发送过期帧 `corr1` 并把 `self.last_corr` 覆盖回旧值，导致客户端看到累计字节倒退。
   - **修复建议**：在 `_send_status()` 中先获取 `send_lock`，在其内短暂获取并释放 `self.state.lock` 完成采样，再于 `send_lock` 保护下完成差分判断、发送与 `self.last_corr` 更新（全文件不存在先持 `state.lock` 再取 `send_lock` 的调用路径，无死锁风险）。

6. **`web_mock.py` `MockState.correction()` 用整数秒截断时间戳，造成 `age_ms` 跳变与 5 s 新鲜窗最多缩短近 1 s**（`tools/web_mock/web_mock.py:294-295, 304-314`，confirmed）
   - **失败场景**：`MockState.correction()` 将 `self.rtcm_last_s[source]` 存为 `int(elapsed)` 而非浮点时刻 `elapsed`。若服务启动 `2.95 s` 后客户端连接 `corr-phone`，刚计入的块即显示 `age_ms = 950 ms`；若 NTRIP 在 `elapsed = 5.95 s` 收到最后一块后停流，到 `elapsed = 10.01 s`（仅过 `4.06 s`）时 `age_ms = 5010 >= 5000`，会提前近 1 s 切换为 `active = "none"`。
   - **修复建议**：用 `rtcm_last_sec[source] = second` 控制每秒最多计入一块，另以 `rtcm_last_at[source] = elapsed` 记录精确到达时刻来计算 `age_ms`。

### Nits

- `components/web_proto` 新增了 `JsonWriter::writeUInt`，目前仅通过 `tools/main_host_check/WebServerCheck.cpp` 间接覆盖，建议在 `test/web_proto/` 补一条直接针对 `writeUInt(0 / INT32_MAX / UINT32_MAX)` 与缓冲区边界的单元测试。

FINISHED

---

## 处理结果（主控复核，2026-12-01）

| # | 处理 | 验证 |
|---|---|---|
| 1 | 已修：`freshAgeMs` 负向容差收窄到 `kMaxClockSkewMs = 1000`，超出判过期；`TestRtcmArbiter` 增加 1000/1001 ms 边界与半周期陈旧记录断言 | test/cellular 5/5（含 ASan） |
| 2 | 已修：`corr-none` 场景 fix=single、hacc 1500 mm；自测断言 fix | web_mock selftest 33 场景 PASS |
| 3 | 已修：`streaming` 同时要求 `ntrip.host` 非空 | 同上 |
| 4 | 已修：压力用例改用最长枚举（single/power_cycle/pin_required/connecting）+ 静态表最长型号 `ZED-F9P` + 全转义 fw；补 P2 蜂窝 hello 预算 | main_host_check 236/236（含 ASan）；status 压力帧 925 B（基线 793 + corr 132），cellular hello 970 B |
| 5 | 已修：`_send_status` 先持 `send_lock` 再采样（锁序 send_lock→state.lock，无反向路径） | selftest PASS |
| 6 | 已修：新增 `rtcm_last_at` 精确时刻计算 `age_ms`，`rtcm_last_s` 仅限流 | selftest PASS |
| Nit | 未做：`writeUInt` 已由 WebServerCheck 边界值 UINT32_MAX 覆盖，暂不新增独立单测 | — |

固件 `builds/WV2-C1-r`：rtk_main.bin 0x1a4fd0（1,724,368 B），12% 空闲。HIL 仍 NOT_RUN（随 R1 合并后统一上机）。
