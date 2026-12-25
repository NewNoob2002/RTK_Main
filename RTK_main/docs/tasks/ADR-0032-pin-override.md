# 任务卡 ADR-0032 第 7 项 — 引脚覆盖与失败回退
状态：进行中
分支：`feat/pin-override`（独立 worktree）

## 目标

允许在样机或小批改线时按功能保存 GPIO 覆盖。设备按单台覆盖、硬件版本默认、产品默认的顺序选定引脚。新覆盖重启后试运行，稳定后转为 active。连续三次启动失败则停用覆盖并进入首次配置，保留条目供检查。

## 授权

- 固件任务允许本地改码、测试和提交。本任务不推送、不创建 PR、不操作硬件。
- 集成任务获准推送特性分支、创建 PR，并在 CI 全绿后合入。HIL、烧录、复位及配置写入和清除仅限 MAC `08:d1:f9:dd:3e:e4` 的 8 MB 测试板。
- 不使用外部账户或测试服务器。不修改 ExternalSpeak、DeviceTool 或只读参考工程。
- 不改冻结文件、版本号、第三方依赖、组件依赖表、预算阈值或门禁白名单。禁止 `efuse` 命令以及在 P2、S20 或 MAC 不符的设备上烧录和测试。

## 范围与设计

- ADR-0032 第 7 项固件实现。功能编号 1–14 固化，只保存改动项，使用版本、CRC、NVS 双副本和写后回读。`freset` 保留覆盖，`factory erase` 清除。
- 合成完整 Profile 后校验芯片封装、Flash、PSRAM、引脚方向、重复占用、受保护资源和绑带脚确认。`hw_rev` 提供按板型与版本查找的机制。
- P2 先执行电源保持，再在 NVS 就绪后发布 Profile。恢复与首次配置禁用覆盖。待确认的失败先于 OTA 切槽处理，稳定的覆盖沿用原 BootGuard 流程。
- 配置热点通过已解锁的 WebSocket `factory.pins.get` / `factory.pins.set` 访问。控制台 `factory pins`、`factory pins set`、`factory pins clear` 沿用 `factory hw` 解锁条件。两端写入共用校验与存储入口。

## 验收

- 主机测试覆盖引脚封装差异、保护与冲突、绑定脚确认、记录损坏和写入中断、试运行转稳定或停用、恢复或首次配置不套用、生产档限制以及 WebSocket 1 KiB 帧上限。
- 本地编译 `p2-4m`、`esp32-4m`、`esp32-8m`，核对现有 Flash、IRAM 和 DRAM 预算，运行 `clang-format` 和 `arch_lint`。集成任务执行完整门禁。
- 集成 HIL 用授权 8 MB 板验证 pending→active，另写一组 pending 并在稳定标记前连续复位三次。确认未切槽，并从首次配置界面读到 disabled 及原条目。最后验证重写、清除与两种恢复出厂的作用范围。

## 文档影响

网页任务更新 `docs/web/ws-protocol.md`。集成任务同步 ADR-0032、`docs/PROGRESS.md`、需求状态表与 HIL 记录，并在同一个 PR 归档任务卡。
