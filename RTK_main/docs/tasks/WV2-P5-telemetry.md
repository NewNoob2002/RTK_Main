# WV2-P5 卫星 / 定位遥测（P5a 后端 + P5b 网页）

分支 `wv2/p5-telemetry`（worktree `RTK_Main-wv2-p5`）。基线 `3e45247`。
`docs/web/ws-protocol.md` 属冻结范围：本任务在分支上起草 §8，合入 main 前需 Architect 签字。

## 1 目标

1. 设备把已有的卫星表（`AppData::gnssSats`，`gnss::SatTable`）和定位（`AppData::gnssFix`，`data::GnssFix`）按需推给网页。
2. 网页新增 Satellites、Position 两页（替换当前 placeholder），只显示真实数据，缺失字段显示 Unavailable，不补 0。

## 2 协议扩展（协议版本仍为 1，旧网页忽略新帧）

### 2.1 订阅

- `{"t":"cmd","id":N,"name":"tele.on"}` / `{"t":"cmd","id":N,"name":"tele.off"}`，无需解锁，应答普通 `ack`。
- 订阅状态按连接保存，断开即清除；重复 `tele.on` 幂等。
- 只有订阅的客户端收到 `sats` / `pos`；未订阅零开销（不编码）。
- 网页只在 Satellites / Position 页面挂载时订阅，卸载时退订；重连后由页面重新订阅（不自动重放其它命令）。
- `hello.caps` 新增 `"tele":["sats","pos"]`，网页据此判断固件是否支持；缺失时页面显示 “Requires firmware support” 空状态。
- 旧固件对未知 cmd 回 `ack ok:false`，网页同样显示上述空状态。

### 2.2 `sats` 帧（每 1 s，仅订阅者）

```
{"t":"sats","age_ms":420,"n":31,"d":"<hex>"}
```

- `age_ms`：设备当前时刻减 `SatTable.updateMs`（uint32 毫秒，饱和到 2^31-1）；表从未发布过时 `n:0` 且省略 `age_ms`。
- `n`：卫星条数（0..63）。
- `d`：小写十六进制，每颗卫星 6 字节 = 12 个字符，按 `SatTable` 原顺序：
  | 字节 | 含义 |
  |---|---|
  | 0 | bit0..3 星座（`gnss::Constellation` 枚举值：0 GPS 1 GLONASS 2 Galileo 3 BeiDou 4 QZSS 5 NavIC 6 SBAS 7 Other），bit7 = used（参与解算，来自 GSA） |
  | 1 | PRN（uint8） |
  | 2 | 仰角，int8 补码，度（-90..90） |
  | 3..4 | 方位角 uint16 大端，度（0..359） |
  | 5 | C/N₀ dB-Hz，0 = 未跟踪 |
- 最坏 63 颗：`d` 756 字符，整帧 < 830 B，满足 1024 B 上限（主机检查需断言）。
- 注意：NMEA GSV 的仰角/方位“未知”在固件里存为 0，网页把 `elev==0 && az==0` 视为位置未知，不画进天空图（仍列入表格）。

### 2.3 `pos` 帧（每 1 s，仅订阅者）

```
{"t":"pos","fix":"fixed","age_ms":180,"lat":"31.234567891","lon":"121.123456789","alt_mm":12345,
 "geoid_mm":-9876,"sats":24,"hdop":72,"pdop":130,"vdop":110,"diff_age_ds":12,"station":1234,
 "hacc_mm":14,"speed_mmps":5,"course_cdeg":12345,"utc":"08:12:33.200"}
```

- `fix` 同 `status.gnss.fix`；`age_ms` = now - `fix.updateMs`；`fix.updateMs == 0`（从未收到 GGA）时只发 `{"t":"pos","fix":"none"}`。
- `lat`/`lon` 为字符串（int64 超出协议 int32），十进制度、9 位小数、负号表示南/西；仅 `fix.valid` 时给出。
- `alt_mm` 为 MSL 海拔，`geoid_mm` 大地水准面差距（椭球高 = alt + geoid，网页计算）；仅 `fix.valid` 时给出。
- `hdop/pdop/vdop` 为 ×100 整数，`0xFFFF` 未知时省略；`diff_age_ds`、`station` 同理。
- `hacc_mm` 规则与 `status.gnss.hacc_mm` 相同（仅 valid 且已知）。`vacc` 当前固件无可靠来源（GST 只解析水平、BESTPOS 垂直轴未入 `GnssFix`），不发送；网页显示 Unavailable。
- `speed_mmps`、`course_cdeg` 仅 valid 时给出；`utc` 为 `hh:mm:ss.sss`。
- 帧最坏约 330 B。

### 2.4 发送纪律

- 在 `pollStatusPush` 之后，同一 1 Hz 节拍；遵守 `kTxReservedCtrlSlots` 预留（发送槽不足时本轮跳过，不排队补发）。
- 两帧每节拍只编码一次，复用 `klinkEncodeFrame` 缓冲，然后对每个订阅者入队。
- 不新增任务、不新增堆分配；读取 `gnssSats` / `gnssFix` 使用现有快照接口。

## 3 P5a 后端（固件 + 主机检查 + mock）

- `main/modules/web/WebLogic.{hpp,cpp}`：纯函数 `buildSatsFrame(const gnss::SatTable&, uint32_t nowMs, std::span<char>)`、`buildPosFrame(const data::GnssFix&, uint32_t nowMs, std::span<char>)`，返回长度，0 表示失败。
- `main/modules/web/WebModule.{hpp,cpp}`：`ClientSlot::teleOn`；`tele.on/off` cmd；`pollTelemetryPush`；`hello.caps.tele`。
- `tools/main_host_check`：编码正确性、最坏 63 颗与最坏 pos 的长度 ≤ 1024、未订阅不发送、断开清除、预留槽规则。
- `tools/web_mock/web_mock.py`：`tele.on/off`、`sats`/`pos` 帧；按场景给确定性数据（none 场景 `n:0` / `fix:none`；fixed 场景 ~30 颗多星座、部分 used、部分 snr=0、1-2 颗 elev/az 未知），坐标缓慢确定性漂移（毫米级），selftest 覆盖。mock 数据仅开发用。
- 文档：`docs/web/ws-protocol.md` 新增 §8（按上文），标注 “待 Architect 签字”。
- 验证：全部主机检查（含 asan）+ `idf.py -B builds/WV2-P5 build`（`. ~/esp/esp-idf/export.sh`），记录固件大小。

## 4 P5b 网页（main/web/app）

- `src/core/protocol.ts`：运行时校验并解码 `sats`/`pos`；非法帧丢弃并计数，不抛异常。十六进制长度必须 = n×12。
- store：`telemetry.sats`、`telemetry.pos`（每帧整体替换），断开时清空。服务层 `tele.on/off` 引用计数（两个页面共享）。
- 环形缓冲（有界，默认 120 点 ≈ 120 s）：hacc、hdop/pdop/vdop、sats used、ENU（以首个有效 fix 为原点，局部切平面近似）。页面不可见时不重绘。
- Satellites 页：SVG 天空图（北在上、方位顺时针、圆心 90°、外圈 0°，15°/30°/60° 环，星座统一配色 + 形状/标签不只靠颜色，used 实心 / 未用空心）、C/N₀ 柱状图（按星座分组，used 区分）、卫星表（星座、PRN、仰角、方位、C/N₀、Used）、星座过滤、点击卫星显示详情；统计 tracked/used/in view。频点过滤：GSV 无频点信息 → 不做，在 telemetry matrix 标 REQUIRES BACKEND。
- Position 页：Lat/Lon（度 + 度分秒切换可选）、MSL 高、椭球高（alt+geoid）、geoid、HACC、VACC=Unavailable、HDOP/PDOP/VDOP、差分龄期/基站 ID、UTC、速度航向；坐标系说明（WGS84 / 接收机输出基准，高度类型明确）；“接收机估计精度，非真实误差”提示一行；精度趋势折线（SVG）与 ENU 散点（SVG，含 1 cm/5 cm/... 自适应刻度）；清空历史按钮。
- 导航：Satellites、Position 归入 Monitor 组；移动端放 More。
- i18n en/zh；R1 视觉风格（tokens、卡片、深浅色）；图表颜色走 tokens。
- 测试：unit（解码、环形缓冲、ENU、skyplot 坐标映射、引用计数）；E2E（mock fixed/none 场景两页、订阅/退订帧、页面切换不泄漏订阅、旧固件空状态）；visual 基线；gzip ≤ 65,536 B 硬上限（报告实际值）。
- 不得修改 `src/core/transport.ts` 的重连/超时语义。

## 5 交付

- 报告 `docs/reports/WV2-P5a-backend.md` / `docs/reports/WV2-P5b-pages.md`，末行 `FINISHED`。
- 不烧录硬件、不推送远端。
