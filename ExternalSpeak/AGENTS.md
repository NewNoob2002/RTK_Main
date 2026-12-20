# ExternalSpeak 规则

蓝牙 SPP 外置喇叭报警器固件，硬件为 P2_BUZZER V1.0（ESP32-WROOM-32E + MAX98357A + HFP6291 + SGM41513），设计见 `RTK_main/docs/adr/ADR-0027-external-speaker.md`。仓库级规则见 `../AGENTS.md`。

- **授权**：修改本工程需要任务卡写明范围（`RTK_main/AGENTS.md` §3）。烧录、串口、efuse 等规则与 RTK_main 相同。
- **共享组件**：`stream_demux`、`app_fw`、`device_proto`、`bt_reconnect` 通过 `EXTRA_COMPONENT_DIRS` 直接引用 `../RTK_main/components/`。不要拷贝到本地修改；要改就在 RTK_main 里改，并同时验证两个工程。
- **协议**：与 RTK_main 之间的报警器链路以 `RTK_main/docs/protocol/alarm_protocol.md` 为准，两侧同一 PR 修改。DBG1 调试协议（`main/Dbg1Proto.*`）改动要同步 ADR-0027。
- **门禁覆盖有限**，没有覆盖的规则要自己遵守：
  - 门禁会跑：G2-external_speak、G2b-external_speak-asan（`test/host`）和 G3b-external_speak（IDF 构建，0 warning）。
  - 门禁不跑：arch_lint、G5 格式检查、doc_check。
  - 需人工遵守：照 RTK_main 的 C 文件规则（不用堆、不用 goto，可恢复错误显式处理），用 `clang-format --style=file:../RTK_main/.clang-format` 格式化（本目录没有自己的 `.clang-format`）；新逻辑放进可主机测试的纯 C 模块（参照 `AlarmLogic.c`）并补 `test/host` 用例。
- **未开始的工作**：E3 组件迁移、E4 低功耗（见 `RTK_main/docs/PROGRESS.md`）。本工程目前没有固件版本号，需要时先立任务卡。
