# WV2-P4b — GNSS / Data Output / Network / NTRIP / Bluetooth / Diagnostics

先读 `docs/tasks/WV2-P4-common.md`（公共规则，必须遵守）。本分片路由：`gnss`、`output`、`network`、`ntrip`、`bluetooth`、`diagnostics`。

## 范围

1. **GNSS**（FM-07–09 只读、FM-14–19，E-04–E-06）：定位速率（成功 / `bad_value` / 超时→unknown）；星座开关按 caps；截止角 Stepper 700 ms 合并、越界本地拦截。
2. **Data Output**（FM-20–46，E-07–E-11）：动态 catalog（revision 处理、configured/default/applied、Off 仅允许时、`ignored>0` 提示、非法历史值 disabled、Base 模式限制）；
   预设（复用 `services/output-presets.ts`，按 catalog 过滤，跳过项在确认框列出）与恢复默认（只发 overridden）——逐条串行批量，进度 + 成功/失败/未执行三组结果，
   不得称为原子事务；GGA Gate 开关与阈值、`GGA held`；“保存到设备” `cmd save`（成功 / `save-fail` / `save-timeout`）。
3. **Network**（FM-47–51、FM-53–57，E-12）：4G 状态（阶段、`enable_pending`、SIM、CSQ 99→`--`、IP）；4G 表单（启用、APN、用户、密码、认证）保存五态，
   `net.enable` 最后发送；Wi-Fi 热点只读（SSID = `hello.bt_name`、当前地址 `location.host`），不得增加 STA/AP+STA 虚假入口。4G 部分按 `has(caps,"net.enable")`。
4. **NTRIP**（FM-52、FM-58–67，E-13、E-14）：表单五态；密码只写不回显、不入 localStorage；caster 改动使源表作废；
   源表独立长请求（33 s）六态 Loading/Success/Empty/Timeout/Error/Retry，进行中按钮禁用，选点填入草稿。
5. **Bluetooth**（FM-72–75，E-16、E-17）：白名单增删（MAC 格式校验、上限 4）、配对窗口。
6. **Diagnostics**（FM-68–71，E-18）：`status.dev` 常驻项；`cmd diag` / `cmd diag.tasks` 渲染与截断提示；前端计数（丢帧、迟到 ACK、超时、重连）——
   只读取已有核心统计，核心缺统计时按公共规则报告，不改 core。
7. 跨页：E-02（断开→退避→恢复，草稿保留）、E-15（刷新不覆盖脏草稿）、E-28（`invalid` 场景无异常无注入）、E-29（caps-change 草稿作废提示）在本分片页面上验证。

## 预算

本分片 gzip 增量 ≤ 14,000 B（以 P4 起点为基准），超出就停下说明来源。

报告：`docs/reports/WV2-P4b-config-pages.md`，最后一行 `WV2-P4b FINISHED`。
