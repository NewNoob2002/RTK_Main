# O1：产品能力位与电台字段（ADR-0023 G7）

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-o1，分支 `feat/o1-radio-caps`，基线 `docs/gnss-output-adr` c6e0f39 之后的卡片提交（含 M1d2 `ca0ac15`）。
- 依据：docs/adr/ADR-0023-gnss-output-layering.md §1.4、§3.8、§7 Q3、§8 第 2 条。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix o1`。冻结文件只追加；不改 frozen.sha256、ADR、PROGRESS。
- 报告：docs/reports/O1-product-caps-radio.md，最后单独一行输出完成标记 O1 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用串口**；HIL 由调度方执行。
- 构建用独立 sdkconfig：`idf.py -B builds/o1-idf -DSDKCONFIG=builds/o1-idf/sdkconfig build`。
- **范围边界**：并行的 O2 改 `main/modules/bt_link/BtLinkGnss.cpp`、GNSS 环、spp_server、`components/gnss/src/BestPosGst.cpp`。O1 不要碰这些文件；`BtLinkModule.cpp` 只改 `setDeviceIdentity` 及其直接调用处。

## 现状
- `components/link_core/services/DeviceService.cpp:217-220` 构造时写模板默认值：product "E1-Lite"、hwVer "V1.1.0"、board "UM980"、radioType "5002D"。
- `main/modules/bt_link/BtLinkModule.cpp:61` `setDeviceIdentity` 只覆盖 product/hwVer/sn/fwVer，所以 P2（无电台）在 App 里显示 5002D。
- `main/board/BoardProfile.hpp:12` `Feature` 只有 kCellular,kOled,kImu,kCharger,kBeeper,kMotor,kLeds。
- `components/link_core/services/ConfigService.cpp` `kIdRadio` 0x0014 返回占位 `radio_`。

## 要做
1. `Feature` 追加 `kRadio`、`kSd`（只追加位）；`Profile` 追加 `radioModel`（`std::string_view`）。现有产品表逐项核对填写：P2 无电台无 SD；其他产品按现有板级事实填写，拿不准的在报告里列出，默认不置位。
2. `DeviceService` 构造不再写任何产品默认值；字段由 `setDeviceIdentity`（或等价组合根接口）按 profile + 探测结果填写：product/hwVer/board（GNSS 模块型号用探测结果，未探测到为空串）/radioType。无 `kRadio` → radioType = `"NONE"`、电台固件版本空串。
3. 0x0014：无 `kRadio` 时 get/set 都回 `02 02`（不支持），不返回占位配置；有电台时行为不变。
4. 0x01 设备信息帧字段顺序/长度不变（只改内容）。核对 PSRAM：启动时 `esp_psram_is_initialized()` 结果记入运行时能力（只记录、`sys` 或 `board` 类控制台输出里可看见，不改其他行为）。
5. 主机测试：无电台 profile → 0x01 电台字段 "NONE"、0x0014 回 02 02；有电台 profile → 原行为；DeviceService 默认构造无模板字符串。
6. 报告列出需要 App 配合的点（与 ADR-0023 §8 第 2 条对照）。

## 验收
- 门禁全绿；ELF/DRAM 前后对比；报告给出 HIL 复测步骤（Nav 连接查看设备信息、电台页）。
