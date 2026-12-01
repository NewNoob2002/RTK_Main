# WV2-R1C 只读审查

**结论：建议修正后合并。** 核实 1 项 high、6 项 medium、5 项 low，未发现 critical。

审查范围为 `git diff be69984^1..b61298a -- main/web/app tools/web_mock`，共 41 个前端文件。对照 ESP-IDF 固件的 WebSocket 编码、配置应用路径、协议 §7 和 ADR-0024。该范围内 `tools/web_mock` 的差异为空。

## High

1. **差分模式绕过表单保存，Discard 无法撤销已下发的模式。** `main/web/app/src/pages/ntrip.ts:18`、`main/web/app/src/pages/ntrip.ts:244`。基线把 `rtcm.source` 和 caster 字段放在同一草稿表单。用户在 `auto` 模式下修改挂载点，再选 Handheld app，当前实现立即发送 `set rtcm.source=phone`。ACK 成功后点击 Discard 只恢复挂载点，模式仍为 `phone`。在 Wi-Fi 配置模式下，这会使正在使用 4G 的设备切到无法接收手簿差分的模式。Chromium 已复现提前发送和撤销不完整，亦确认负 ACK 能将分段控件回滚到已确认值。建议让分段控件编辑同一个草稿，由 Save 串行提交，Discard 一并丢弃。

## Medium

2. **部分 `corr` 帧把不可用字段显示成确定状态。** `main/web/app/src/ui/receiver-status.ts:42`、`main/web/app/src/pages/ntrip.ts:278`。先收到 `active=ntrip, mode=auto, age_ms=50`，随后收到 `corr: {drop: 2}`，顶部、概览和 Correction 的 Live 标题会把缺失的 `active` 显示成“No correction”，Live 模式行还从 config 补回 `rtcm.source`。协议规定，随帧出现的组整体替换，缺失字段表示不可用。`active=none` 才是设备明确报告无差分。建议分别处理整组未收到、组内缺字段和明确报告 `none`，仅在旧固件始终未提供 `corr` 时使用兼容回退。

3. **全局“退出到蓝牙”超时或被拒绝时缺少可见反馈。** `main/web/app/src/ui/shell.ts:124`、`main/web/app/src/ui/shell.ts:221`。从侧栏或移动 More 抽屉确认退出，若设备不回 ACK，弹窗已关闭，按钮在超时后恢复可用，“Outcome unknown. Reconnect to synchronize.” 仅写入视觉隐藏的 live region。Chromium 已复现，用户可能再次提交一个结果未知的重启命令。System 页原入口在 `main/web/app/src/pages/system.ts:75` 有可见结果。建议让两个入口共享可见结果及无障碍播报。

4. **用方向键选择差分模式后，ACK 完成时焦点落到页面主体。** `main/web/app/src/pages/ntrip.ts:252`、`main/web/app/src/ui/components/shared.ts:25`。键盘聚焦 Auto 后按右方向键，原生 radio 选中 Handheld app，pending 同步禁用组内所有 radio。用 250 ms 的模拟 ACK 验证，成功回显后 `document.activeElement` 仍是 `BODY`，继续按方向键无法在组内操作。建议保留焦点并在处理函数内阻止重复提交，或在请求结束时恢复焦点。

5. **Output 行保留本地失败状态，掩盖随后确认的设备值。** `main/web/app/src/pages/output.ts:67`、`main/web/app/src/pages/output.ts:375`、`main/web/app/src/pages/output.ts:388`。本浏览器设置 GGA 为 2 s 被拒绝后，另一客户端成功设置同一行。目录刷新后 Period 和 Applied 列都更新为 2 s，Status 仍为 Failed。Chromium 已用拒绝 ACK 和随后刷新的目录复现。建议在目录确认该行配置或实际值已变化时清除旧失败标记，或将该标记关联到被拒绝的那次编辑。

6. **组件陈列页的浅色和深色视觉基线未包含当前差分导航与顶栏。** `main/web/app/tests/e2e/visual/foundation.spec.ts:58`、`main/web/app/src/ui/shell.ts:315`、`main/web/app/src/core/router.ts:15`。使用工作区现有基线运行完整 E2E，浅色和深色陈列截图均未通过。实际图新增 Correction 导航项和顶栏 RTCM 状态胶囊，基线仍是变更前的壳层。建议审阅这两处变化后同步对应基线，保留现有图像比对阈值。

7. **移动顶栏的连接点用同形色点区分状态。** `main/web/app/src/styles/layout.css:65`、`main/web/app/src/styles/layout.css:77`、`main/web/app/src/ui/shell.ts:126`。360 px 下，连接状态文字被裁成 1 px 并完全剪裁。在线时页面提示条也隐藏，顶栏只剩圆点；连接中、断线和在线使用相同形状，仅改变颜色，触屏没有可直接读到的顶栏文字。建议提供可见短标签，或用不同形状再配可访问名称。

## Low

8. **Output 批量请求结束后，进度横幅仍显示正在应用。** `main/web/app/src/pages/output.ts:152`、`main/web/app/src/pages/output.ts:229`。5 项预设的第 2 项失败后，实际只发送 2 项，详情正确列出 3 项未执行，但横幅继续显示“Applying 1 / 5”和“3 waiting”。Chromium 已复现。建议为结束状态显示已应用、失败或未知、未执行的实际计数。

9. **展开 Overview 卡片会短暂显示被能力守卫排除的 Correction 入口。** `main/web/app/src/ui/components/display.ts:71`、`main/web/app/src/pages/overview.ts:192`。设备既无 `corr.links` 又无 `net.enable` 时，概览初始正确隐藏配置链接。折叠后再展开 Correction 卡片，`card()` 会将链接设为可见，点击后进入“不支持”页。Chromium 已复现。建议让卡片折叠与能力条件各自控制一层容器的可见性。

10. **无蜂窝 IPv4 时，桌面顶栏显示 IP 占位符。** `main/web/app/src/ui/shell.ts:319`、`main/modules/web/WebLogic.cpp:463`。4G 尚未获得地址时，固件发 `cellular.ip="--"`。顶栏仅检查字符串是否为空，因而在连接文字后显示 `--`，违背 R1 的无 IP 则省略要求。Chromium 已确认桌面顶栏可见。建议将协议占位符与空地址同样处理。

11. **Output 页签在 360 px 下的触控高度为 40 px。** `main/web/app/src/styles/components.css:296`、`main/web/app/src/styles/components.css:665`。页签样式的选择器优先级高于移动端通用按钮规则，实际高度低于设计系统对手机主要控件约定的 44 px。Chromium 已测量。建议移动端页签应用同一触控尺寸 token。

12. **P4b 移动审阅图绕开了固定底栏的覆盖行为。** `main/web/app/tests/e2e/p4b-pages.spec.ts:522`。截取这 6 页的移动全页图前，测试把底栏改为 `position:static`，并替换正文底部留白。若生产样式出现固定底栏遮挡保存条或正文末项，截图仍会显示两者顺序排列，现有断言只检查横向溢出。建议保留全页审阅图，并验证真实视口滚到底时底部操作可见且可点。

## 验证

| 命令或检查 | 结果 |
| --- | --- |
| `git diff --check be69984^1..HEAD -- main/web/app tools/web_mock` | PASS |
| `npm run typecheck` | PASS，生产与测试 TypeScript 均通过 |
| `npm run check:contrast` | PASS，124 组 |
| `npm test` | PASS，17 个文件、150 项。首次执行受本机回环监听权限限制，获准后在同一临时副本重跑通过 |
| `npm run e2e -- --workers=4` | FAIL，86 通过、2 失败，均为组件陈列视觉基线。使用仓库附带的 Chromium 与现有快照副本 |
| `node review-r1c.mjs` | PASS，临时 Chromium 探针复现报告列出的交互与显示问题。另测 360 px 下中英文 Overview、Correction、Output、System、Network，样本页面未出现横向滚动 |
| `python3 tools/web_mock/web_mock.py --selftest` | PASS，33 个场景与 HTTP、WS、OTA 自测 |
| `cmp` 对照 HEAD 与临时 WebUI 构建产物 | PASS，`app.js` 和 `app.css` 分别逐字节一致 |
| 固件实机、Safari 12 | NOT_RUN，本次为代码审查及本机 Chromium 验证 |

E2E 通过了现有的普通刷新保留草稿、危险操作确认、NTRIP 源表跨页与 33 秒超时、批次按 ACK 停止的用例。生命周期用例通过了 50 次路由循环，订阅与监听数量恢复到基线。中英文键一致性用例通过，所查改动中的设备字符串经文本节点、`textContent` 或表单值写入。临时副本保留了测试产物，仓库仅新增本报告。

FINISHED
