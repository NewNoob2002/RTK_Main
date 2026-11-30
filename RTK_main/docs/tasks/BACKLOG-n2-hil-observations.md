# N2 HIL 遗留观察（2026-11-28，整机 P2 v1.41 SN 1826M0056 + SingularNav）

后续排查，暂不修。

1. **Nav NTRIP 页密码为空**：Work mode → Network rover → Ntrip Client 页，Password 栏空白（用户名 guotianci2026 正常显示）。
   未确认是设备 0x0C/NTRIP 查询应答未回传密码，还是 Nav 有意不回显。排查：抓 PROTO trace 看 NTRIP 查询应答负载的密码字段，对照旧固件 P2_V3.1_IDF。
2. **Nav NTRIP 页 Status 显示 off**：观察时 4G 与 NTRIP 均已被 Reconfigure 关闭，属预期；4G/NTRIP 恢复（streaming）后未复看。
   排查：NTRIP streaming 时进入该页，确认 Status 字段来源与取值映射。

## 初步定位（2026-11-28，对照旧固件 P2_V3.1_IDF）
- 密码：旧固件 0x12 查询应答在 Password16@76 回传明文密码（user_bt_message.c 0x12 分支）；新固件
  `cellular::encodeNtripPhoneConfig`（components/cellular/src）只写 enable/IP/domain/port/user/mount/status，**不写密码**。
  属有意省略还是遗漏待定：回传则恢复旧行为，不回传则 Nav 重新保存时可能把空密码写回（需确认 onSetNtrip 对空密码的处理）。
- Status：旧固件 [108]=RTK_status，0=opening、1=open（无"错误/关闭"值）；新固件 `ntripPhoneStatus` 返回 0=connecting/requesting、
  1=streaming、2=idle/table/error。需在 streaming 时复看 Nav 显示，确认 Nav 对 0/1/2 的映射。

## N2g 处理状态

1. 密码项已实现。0x12 查询在字节 76–91 回填密码，主机回归覆盖 Nav 原样回写后从 NVS 重载。
2. 状态项已实现。0x12 查询在 `streaming` 时回 1，其余状态回 0，主机单测覆盖全部会话状态。

SingularNav 页面显示与保存行为待 HIL 验收。见 [N2g 报告](../reports/N2g-nav-ntrip-page.md)。
