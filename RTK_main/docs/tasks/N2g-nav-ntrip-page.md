# N2g — Nav NTRIP 页：密码回显与 Status 取值对齐旧固件

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n2g，分支 `feat/n2g-ntrip-page`，基线 = `feat/n2-ntrip` 当前 HEAD。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix n2g`。冻结文件只追加；不改 frozen.sha256、ADR、PROGRESS。
- 不要上板、不要占用 /dev/ttyUSB0。完成后在 docs/reports/N2g-nav-ntrip-page.md 写报告，最后单独一行输出完成标记 N2g 加连字符加 FINISHED。
- 背景：docs/tasks/BACKLOG-n2-hil-observations.md；旧固件 /home/gtc/Desktop/workspace/ESP32_PROJ/P2_V3.1_IDF（main/user_src/user_bt_message.c 0x12 分支）。

## 问题
1. `cellular::encodeNtripPhoneConfig`（components/cellular/src/NtripTypes.cpp:231）不写密码字段 → Nav NTRIP 页密码为空。
   风险：用户在 Nav 中不重输密码直接保存，`onSetNtrip`（main/modules/bt_link/BtLinkModule.cpp:352）把空密码写入 NVS，NTRIP 鉴权失败。
2. `ntripPhoneStatus`（NtripTypes.cpp:255）返回 0/1/2；旧固件只有 0=opening、1=open，Nav 不认识 2。

## 决定（调度方已定）
1. 查询应答按旧固件在 Password 字段（偏移按旧固件 Password16@76，核对 kPhonePassOfs）回传明文密码，与旧固件一致（链路已配对；旧固件同样回传）。
2. Status 只输出旧固件取值：streaming → 1，其余 → 0。
3. 单元测试：encode/decode 往返含密码；状态映射；Nav 原样回写查询结果不丢密码。
4. 更新相关注释/契约文档与 BACKLOG 条目状态。
