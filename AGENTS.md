# RTK_Main 仓库代理须知（总入口）

本文件对仓库内所有工作生效；进入子工程后再叠加该目录下的 `AGENTS.md`，更具体的规则优先。

## 仓库地图

| 目录 | 内容 | 规则文件 |
| --- | --- | --- |
| `RTK_main/` | P2 RTK 主固件（ESP-IDF v6.1.1，C++20 子集 + C） | `RTK_main/AGENTS.md`（冻结文件） |
| `ExternalSpeak/` | 蓝牙外置喇叭报警器固件（C 为主，复用 RTK_main 四个组件） | `ExternalSpeak/AGENTS.md` |
| `server/fence-test/` | 围栏 MQTT 测试服务端、设备模拟器、一致性工具（TypeScript/Node，**仅测试**） | `server/fence-test/AGENTS.md` |
| `.github/workflows/gates.yml` | CI，逻辑全部在 `RTK_main/tools/ci/run_gates.sh` | — |

产品功能、构建与文档索引见 `README.md`；进度见 `RTK_main/docs/PROGRESS.md`；客户需求状态见 `RTK_main/docs/requirements/REQ-GAP-STATUS.md`。

不当作现行规则或源码的内容：`RTK_main/builds/`（构建产物与交付包）、`RTK_main/reference/`（只读历史实现）、`node_modules/`、ADR 与 `docs/reports/` 里引用的旧章节号。

## 红线（摘要，完整条款见 `RTK_main/AGENTS.md` §3）

- **任何情况禁止**：`efuse` 命令；修改 `../E1-5.4` 与 `RTK_main/reference/`；通过关告警、删测试、改冻结文件、往白名单塞条目来绕过门禁。
- **需任务卡或用户明确授权**：烧录、`monitor`、擦除与串口 HIL；`git push`、开 PR、合入 `main`；引入第三方依赖；改组件依赖表与预算阈值；改固件版本号；使用外部账户与测试服务器；跨工程修改 ExternalSpeak。

## 工作流

1. **任务卡**：放在 `RTK_main/docs/tasks/`，模板见 `RTK_main/docs/dev/templates.md`。授权范围写在卡里，没写即未授权。
2. **独立 worktree + 特性分支**：从 `origin/main` 拉出，分支前缀用 `feat/`、`fix/`、`refactor/`、`docs/`、`chore/`、`integ/`。CI 只对这些前缀的推送触发，`t3/` 等其他前缀推送后不跑 CI。
3. **实现**：同一 PR 内按 `RTK_main/docs/dev/doc-map.md` 同步文档，包括 PROGRESS、需求表与任务卡归档；用 PR 号引用，不写合并提交号。
4. **本地门禁**：`RTK_main/tools/ci/run_gates.sh`。
5. **交叉评审**：评审者复跑门禁，逐条核对报告里的“文档影响”和“白名单与预算变更”。
6. **HIL**：涉及硬件行为时做，规程见 `RTK_main/docs/dev/hil.md`。
7. **合入**：经授权后 push 并通过 GitHub PR 合入 `main`。
8. **合入后补记**：只有合入后才得到的结果（如补做的 HIL）才需补记，随下一个 PR 提交，不单独开同步 PR。

## 并发

- 一个代理对应一个 worktree。在共用的检出目录里禁止切换分支、`stash`、`reset`、`clean`、`restore`。
- 发现别人未提交的改动时保留并绕开；有冲突就上报，不要覆盖。
- 并行跑门禁时各用不同的 `--prefix`，构建目录才不会互相覆盖。

## 提交

- 提交说明用英文，格式 `type(scope): summary`，type 取 `feat`、`fix`、`refactor`、`perf`、`docs`、`test`、`chore`；一次提交只做一个逻辑变更。
- 特性分支上可以自行 commit。
- 只改格式或只改名的提交要单独提交，并登记到 `.git-blame-ignore-revs`。
- 文档豁免写成 trailer：`Doc-Impact: none [<ID>] — <理由>`（见 doc-map）。
- 来源与协作者信息写在 commit trailer，不写进源文件。

## 跨工程联动

- 改 `RTK_main/components/` 里的 `stream_demux`、`app_fw`、`device_proto`、`bt_reconnect` 会同时影响 ExternalSpeak，两边都要构建和测试（G2-external_speak、G3b-external_speak）。
- 改协议时，以下几处在同一 PR 一起改：
  - `RTK_main/docs/protocol/`
  - MQTT Schema 与向量（`RTK_main/docs/protocol/mqtt/`）
  - `server/fence-test/protocol/`
  - 网页 `RTK_main/docs/web/ws-protocol.md`
  - 对外交接包 `RTK_main/docs/handoff/`
- 改门禁或 CI 时，同步 `RTK_main/AGENTS.md` 与 doc-map。

## 凭证

NTRIP、PointPerfect、MQTT、ThingsBoard、测试 VPS 的账户和令牌，只通过环境变量或 gitignore 里的 `.env` 传入。不写进仓库、脚本、命令行参数、任务卡或报告；日志落盘前打码。

## 其他

- 回复、文档、代码注释用中文（术语保留英文），提交说明用英文。
- `RTK_main/.codegraph/` 已建 CodeGraph 索引，定位代码优先用它。
