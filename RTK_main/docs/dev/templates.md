# 任务卡、ADR 与报告模板

## 1. 任务卡（`docs/tasks/<卡号>-<主题>.md`）

```markdown
# 任务卡 <卡号> — <主题>（REQ-xxx）
状态：待执行 / 进行中 / 待 HIL / 已合入（日期）
分支：`feat/<名>`（独立 worktree）

## 目标
<要解决的问题与完成后的可观察行为>

## 授权
- 上板 / 串口 HIL：是 / 否（产品板与 SN）
- 外部账户与测试服务器：<哪些，凭证经哪个环境变量>
- 跨工程：ExternalSpeak / server/fence-test 可改范围
- 冻结文件、组件依赖表、预算阈值、版本号：<逐项写明，没写即未授权>

## 范围与设计
<涉及模块、相关 ADR；需要新 ADR 时写编号>

## 验收
- 门禁：`run_gates.sh` 全量（或说明 NOT_RUN 项及原因）
- 主机测试：<新增或修改的用例>
- HIL：<步骤与通过条件>

## 文档影响
<按 docs/dev/doc-map.md 列出要同步的文档>
```

归档：评审通过后，在同一 PR 的最后一个提交把任务卡移出工作树，`docs/PROGRESS.md` 登记 PR 号与 `git show <sha>:RTK_main/docs/tasks/<卡>.md`，其中 `<sha>` 是该 PR 内仍含任务卡的提交。

## 2. ADR（`docs/adr/ADR-<四位编号>-<主题>.md`）

```markdown
# ADR-xxxx <标题>
- 状态：草案 / 已批准（日期，批准人） / 已实施（提交） / 被 ADR-yyyy 替代
- 日期：<起草日期>
- 范围：<影响的模块、分区、协议>
- 关联：<ADR、REQ、协议文档>

## 背景
## 决定
## 备选与取舍
## 影响（内存、Flash、兼容性、HIL）
## 修订记录
- YYYY-MM-DD：<改了什么、为什么、对应提交>
```

编号取现有最大值加 1，作废的编号不复用。同一主题以编号大者为准。

## 3. 实施与 HIL 报告（`docs/reports/<卡号>.md`、`docs/reports/HIL-<卡号>.md`）

```markdown
# <卡号> 实施报告
分支 / 提交：`<branch>` `<sha>`；基线：`main@<sha>`

## 改动
<按模块列出，说明行为变化>

## 验证
| 项 | 结果 | 证据 |
| --- | --- | --- |
| G1–G6x 主机门禁 | PASS / FAIL / NOT_RUN | 日志路径 |
| G3/G5b/G7x IDF 门禁 | … | … |
| CI | … | run 链接或“未推送” |
| HIL | … | `docs/reports/HIL-<卡>.md` |

## 白名单与预算变更
<新增的 heap/stack/volatile/动态任务/virtual 白名单条目及理由；无则写“无”>

## 文档影响
<逐项：已更新的文件，或“无影响（理由）”>

## 未完成与风险
<NOT_RUN / BLOCKED 项及原因>
```
