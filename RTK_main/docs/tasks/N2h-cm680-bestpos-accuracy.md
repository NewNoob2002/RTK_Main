# N2h — CM680 水平精度改用 BESTPOSB（OLED + Nav）

- 工作树 /home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n2h，分支 `feat/n2h-bestpos`，基线 `hil/n2-all`。
- 门禁 `tools/ci/run_gates.sh --base 60b2218 --prefix n2h`；冻结文件只追加，不改 frozen.sha256/ADR/PROGRESS（需改 ADR 时在报告里提出）。
- 不要上板、不占 /dev/ttyUSB0。报告 docs/reports/N2h-cm680-bestpos-accuracy.md，最后单独一行 `N2h-FINISHED`。
- 手册：/home/gtc/Desktop/workspace/ESP32_PROJ/P2 手持式GNSS接收机项目/CM680系列高精度模组产品数据接口协议V1.2.8.pdf（6.1.1 BESTPOS、表 9-24 二进制头、6.2.8 GPGST）。

## 实测事实（2026-11-30 整机 CM680）
- GST 标准差只有 1 位小数：`$GNGST,020037.000,25.7,6.5,5.1,67.9,6.3,5.3,8.2*79`；固定解 → `0.0` → OLED 与 Nav 都显示 0.00 m。
- `LOG COM1 BESTPOSA ONTIME 1` → `response: ERROR`；`LOG COM1 BESTPOS ...` → ERROR；**`LOG COM1 BESTPOSB ONTIME 1` → OK**。
- 当前 demux 不识别 NovAtel 二进制帧（BESTPOSB 计入 unknown）。

## 要求
1. demux 增加 NovAtel/OEM 二进制帧解码（同步 AA 44 12、头长、消息长、CRC32），仅在 optisens/CM680 族启用，不影响其它族与 RTCM/NMEA 解析；有界、无堆。
2. 解析 BESTPOS：latσ/lonσ/hgtσ（float m）、solstatus/postype、#solnSVs。水平精度 = sqrt(latσ²+lonσ²)，存为 mm 精度字段（fix 新增或把 hAccCm 换成 mm，评估调用方：OLED、GnssWorkMode survey-in 判据、CLI）。CM680 有 BESTPOS 时优先，否则仍用 GST；BESTPOS 超时（>3 个周期）回退 GST。
3. CM680 配置序列加入 `LOG COM1 BESTPOSB ONTIME <与定位同频>`（按现有 output/rate 机制；gnss out 能显示）。
4. OLED：显示到 0.001 m 或 0.01 m（向上取整，非 0 精度不显示 0.00）；与旧固件一致不再 ÷2，显示真实 1σ。
5. Nav：Nav 从转发的 GST（0x0021 订阅/默认推送）自算精度。对 CM680，转发前把 GST 的 latstd/lonstd/altstd 用最新 BESTPOS 值改写为 3 位小数并重算校验和（仅当 BESTPOS 新鲜）；长度上限检查。
6. 单测：二进制帧 CRC/截断/重同步；BESTPOS 字段；GST 改写（校验和）；回退；OLED 格式化。
