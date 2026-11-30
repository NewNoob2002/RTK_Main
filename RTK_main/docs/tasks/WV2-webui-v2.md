# WV2 — SingularXYZ RTK WebUI V2（总任务卡）

分支 `feat/webui-v2`（worktree `../RTK_Main-wv2`）。Architect：Claude。HIL 通过前不合入 main。

## 用户决定（2026-11-30）

| 项 | 决定 |
|---|---|
| 工具链 | 开发期 npm：TypeScript + Vite + Vitest + Playwright，仅开发期使用；构建产物写回 `main/web/ui/` 并入库，固件构建仍由 `tools/web_mock/pack.py`（Python 标准库）打包，ESP 构建不依赖 node。需修订 ADR-0017 §83-85（Architect 负责）。授权 `npm ci`/`npm install` 及 Playwright 浏览器下载联网 |
| 资源预算 | 生产页面 gzip 后硬上限 64 KiB（65,536 B），含 HTML/CSS/JS/logo/图标；仍为单文件内联 + 单请求 |
| P1 遥测 | 纳入，作为独立后端任务（新增 `sat` 分页帧与 `pos` 状态组，协议 v1 增量兼容，单帧 ≤1024 B），P4 完成后单独分支，HIL 测堆 |
| 调研 | 授权联网克隆参考仓库到 `builds/web-research/`（只读分析，不入库） |
| 主题 | Light / Dark / System，默认 System；localStorage 不可用时降级 |

## 硬约束（摘要，原需求见用户 prompt，本卡为准）

- 功能不退化、协议不破坏（`docs/web/ws-protocol.md` v1；双向单帧 ≤1024 B）、资源不失控、测试不造假。
- 生产离线：无 CDN/外部字体/外部请求/Mock 回退。
- 不改 GNSS 驱动、RTOS 调度、BT、NVS 格式、OTA bootloader/分区、Factory 鉴权。后端改动仅限 P5a 独立任务。
- 不得把 Mock 结果当真机结果；无测量条件标 `NOT VERIFIED`。
- 实现方不改冻结文件（`docs/**` 除 `docs/reports/`，见 AGENTS.md §4）；交付文档草稿写 `docs/reports/WV2-*.md`，Architect 审核后移入 `docs/web/`。
- 截图、克隆仓库、测试证据放 `builds/web-artifacts/`、`builds/web-research/`（不入库）。
- 不 git commit/push（Architect 负责），不 flash、不连串口。

## 阶段

P0 调研与审计 → P1 设计 → P2 基础层 → P3 UI 基础 → P4 P0 功能迁移 → P5a 后端遥测 / P5b 可视化 → P6 回归 → P7 交付与 HIL。
每阶段一张子任务卡 `docs/tasks/WV2-P<n>-*.md`。
