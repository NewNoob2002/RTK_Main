# PP1 实施报告 — 按产品拆分引脚表与资源冲突检查

分支：`feat/product-profiles`；基线：`main@77abf1f4`；ADR-0032 实施拆分第 1 项

实施：A 由 agy Helium medium，B 由 agy Neon high，整合、规范修正与验收由 Claude 完成。

## 改动

- P2 与 E1 的配置移到 `main/board/products/P2V141.hpp`、`E1DevKit.hpp`；`BoardProfile.cpp` 只保留注册表与判定函数。
- 新增 `main/board/ResourceCheck.hpp`，在注册表处对每个产品做编译期检查：引脚不存在、占用 Flash/PSRAM 引脚、只能输入的引脚作输出、重复占用、UART 超限或重复、I2C 引脚不一致。报错含冲突类型与编号。
- 芯片封装与 PSRAM 是产品族属性，在注册表处统一给出。检查规则已覆盖 U4WDH（S20）与 D0WDR2-V3。
- `Profile` 字段数变化时检查器的守卫编译失败，避免新引脚漏检。

## 验证

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 字段快照 | PASS | 拆分前后的代码均通过；对产品头文件做 67 处单值改动，全部被发现 |
| 冲突检查 | PASS | 7 种注入错误全部编译失败；从检查中删除 10 个字段，测试全部发现 |
| 固件引脚表 | PASS | PRODUCTION ELF 中 `kProfiles`（2×188 B，含字符串与安全输出）与改动前 `705cd14e` 逐字段一致 |
| 全量门禁 `--base origin/main --prefix pp1` | PASS，72 passed、0 failed | `builds/pp1-logs/` |
| CI | PASS，4/4 | PR #34，`c6111654` |
| HIL | NOT_RUN | 运行期行为与数据不变，任务卡未安排 |

首轮全量门禁 70 项通过、2 项失败（G6 文档注释、G5b 静态分析），均为检查器的规范问题，已修正后重跑。任务卡只要求代理跑主机测试，没有包含这两项，后续任务卡应加入。

镜像大小与静态 DRAM 不变（PRODUCTION 1,717,072 B、DRAM 106,660 B）。

## 白名单与预算变更

无。

## 文档影响

- ADR-0032：状态改为已批准，随本 PR 合入。
- ADR-0015：补充产品文件位置与编译期检查说明。

## 未完成与风险

- 检查只覆盖注册表中的静态配置。单台设备的引脚覆盖须在写入时复用同一套规则（ADR-0032 第 7 项）。
- PICO-V3-02 封装未登记，使用前须补充其引脚规则。
