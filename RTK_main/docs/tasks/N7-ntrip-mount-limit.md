# N7 0x11 挂载点上限 32 与满 16 字符名

## 背景

- Nav 通信手册 0x11：`[0]` NC Number、`[1]` MP Number（1 B）、`[2..3]` 保留、`[4]` 起每项 16 B ASCII，不足 16 B 补 0x00；报文长度由 MP Number 决定，协议本身不限 15 项。
- 现状上限 15 项来自 N2（`8bb2144`）自定的 `kNtripMountCount = 15U`（`components/cellular/include/cellular/NtripTypes.hpp:22`），无文档理由；PHONE 帧 payload 上限 `proto::kMaxPayload = 1024`（`components/device_proto/include/proto/Frame.hpp:21`），可容 63 项。
- 名字只存 15 字符：`kNtripMountBytes = 16U` 含结尾 0，`NtripClient::tableLine` 截到 `kMaxMountName = 15`（`components/cellular/src/NtripClient.cpp:15,269`）。正好 16 字符的挂载点被截短后无法用于连接。
- 0x11 应答数组 `std::array<uint8_t, 244>` 建在 kLink 任务栈上（`components/link_core/services/PhoneCompatService.cpp:475-520`，两处）；N3d HIL kLink 栈余量最低约 784 B，不能直接放大。

## 要求

1. 挂载点缓存上限改为 **32** 项；0x11 应答最大 4 + 32×16 = 516 B。
2. 每项支持满 **16** 字符，线上格式不变（16 B，不足补 0x00，正好 16 字符时无结尾 0）。内部存储可改为 17 B 带结尾 0，或 16 B + 长度，由实现选择，但所有读者（0x11 编码、Web `main/modules/web/WebLogic.cpp:734`、控制台等）必须按非 0 结尾安全处理。
3. 源表中名字 **超过 16 字符** 的条目：不截断写入（截断名无法连接），跳过并计数；`tableMountCount_` 语义保持“源表总条数”，另增“因过长跳过”计数，在控制台 ntrip 状态中可见。前 32 个可用条目按源表顺序保留。
4. 0x11 应答缓冲移出 kLink 栈：用服务内静态/成员缓冲或复用已有发送缓冲，`handleMountpoints` 与 `pollMountpoints` 共用；注意并发（双 SPP 通道）下同一缓冲的生命周期，必要时说明为何安全。
5. 检查挂载点缓存的所有副本（如 `main/def/NetDef.hpp:104` 的 `cellular::NtripMounts mounts{}`），避免多份 512 B 副本；报告列出常驻 RAM 变化，目标 ≤ 约 300 B。
6. 修正过时注释 `components/link_core/include/core/services/GnssService.hpp:25`（`kMaxPayload（256 B）` → 1024 B）。
7. 同步文档：`docs/reports/N2-ntrip-rtcm-source.md` 的“最长 244 B，15 项”说明不改历史报告，改在 ADR-0021 §2.6 / 协议说明处写新上限；`NtripTypes.hpp` 注释。

## 测试

- 主机：源表 0/1/15/16/32/33/40 项；名字 15/16/17 字符；0x11 编码长度与逐字节内容（16 字符无 0 结尾）；Web 列表；跳过计数。常规 + ASan/UBSan。
- Web 测试、`idf.py build` 零告警、冻结校验；记录 app/DRAM/静态变化。

## HIL（单独派发）

1. 使用含 ≥ 32 个挂载点、且含 16 字符名的 caster（若现用 `47.103.96.216:8080` 不满足，可在测试 VPS 34.150.68.236 起临时 NTRIP 源表服务，测完关闭）。
2. Nav 0x11 拉表：MP Number=32，第 16 字符名完整；选 16 字符挂载点连接到收流。
3. 堆：BT 空闲低水位 ≥ 40,960 B；PHONE 会话 + 0x11 拉表期间记录低水位（PHONE 低点为已知问题，见 `docs/PROGRESS.md`，与 main 对照）。
4. 栈：0x11 拉表后 `sys tasks` 中 link 栈余量不低于 main 对照。

报告：`docs/reports/N7-ntrip-mount-limit.md`，最后一行 `FINISHED`。
