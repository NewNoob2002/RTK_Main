# WV2-P4a — Firmware / System / Factory

先读 `docs/tasks/WV2-P4-common.md`（公共规则，必须遵守）。本分片路由：`firmware`、`system`、`system/factory`。

## 范围

1. **Firmware**（FM-82–85，E-19–E-23）：`/ota/info` 展示（运行版本、分区、镜像状态、备用版本、最大尺寸；`ota-info-fail` 错误态 + 重试）；
   文件选择与本地预检（复用 `src/services/ota-header.ts`：错文件/错 project/空/截断/超大/快速切换文件/同版本提示）；
   状态机 Idle → File Selected → Header Validated → Ready → Uploading → Verifying → Accepted/Rebooting → Boot Confirmed（仅重连后版本确认）+ 独立失败态；
   上传进度（100% ≠ 验证成功）、停滞 45 s / 总 180 s（沿用 V1 常量）、断开、服务端全部错误码逐码文案（`WebOtaReply.hpp:23–51`，未知码显示原码）；
   OTA 期间全局 `op` 独占，普通设置禁用（E-22），Header 显示 Upgrading/Rebooting；
   回滚：`other == null` 禁用、409 `no_valid_other`、busy、成功，二次确认说明影响（重启、断开 Wi-Fi）。
   这是安全关键页面：保护程度不得低于 V1 `app.js` 的 OTA 实现，逐项对照并在报告列表说明。
2. **System**（FM-76–78、FM-87，E-25、E-26、E-35、E-34 复位）：设备信息只读、控制台档位只读（E-35）、主题三态与语言（复用 `ui/preferences`）、
   卡片折叠复位、退出回蓝牙（`bye` 终态，不重连，二次确认说明后果）、空闲自动退出提示；“维护”区入口进入 Factory。
   替换 `placeholder.ts` 中 system 的本地偏好逻辑（placeholder 本身不改，routes-a 先拦截 system 路由）。
3. **Factory**（FM-79–81，E-24、E-33 中 LOCKED/UNLOCKED）：解锁（设备端鉴权，失败 `bad_value`）、会话级授权、断线清除解锁态；
   SN 写入；恢复出厂二次确认（清配置 / 重启 / 断 Wi-Fi 逐项说明）。不得把隐藏按钮当权限控制；不得在测试/截图/报告中出现真实凭证（mock token 可用）。

## 预算

本分片 gzip 增量 ≤ 8,000 B（以 P4 起点 `builds/web-dist/index.html.gz` 为基准），超出就停下说明来源。

报告：`docs/reports/WV2-P4a-firmware-system-factory.md`，最后一行 `WV2-P4a FINISHED`。
