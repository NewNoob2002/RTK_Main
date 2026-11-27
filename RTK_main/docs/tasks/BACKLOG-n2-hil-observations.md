# N2 HIL 遗留观察（2026-11-28，整机 P2 v1.41 SN 1826M0056 + SingularNav）

后续排查，暂不修。

1. **Nav NTRIP 页密码为空**：Work mode → Network rover → Ntrip Client 页，Password 栏空白（用户名 guotianci2026 正常显示）。
   未确认是设备 0x0C/NTRIP 查询应答未回传密码，还是 Nav 有意不回显。排查：抓 PROTO trace 看 NTRIP 查询应答负载的密码字段，对照旧固件 P2_V3.1_IDF。
2. **Nav NTRIP 页 Status 显示 off**：观察时 4G 与 NTRIP 均已被 Reconfigure 关闭，属预期；4G/NTRIP 恢复（streaming）后未复看。
   排查：NTRIP streaming 时进入该页，确认 Status 字段来源与取值映射。
