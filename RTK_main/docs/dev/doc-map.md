# 代码 → 文档同步映射表

用途：改动代码时确定**同一 PR** 里必须同步的文档。“映射表”一节同时是门禁 G6i（`tools/ci/doc_sync.py`）的输入，改格式前先看脚本。

## 规则

1. **同 PR 同步（设计与行为类）**：ADR、协议、`README.md`、`main/web/DESIGN.md`、交接包、需求表证据列，随代码在同一 PR 修改。门禁只要求“必须同步”列至少改一份；其余相关文档仍须按“需复核”列逐项检查，评审逐条核对报告中的“文档影响”。
2. **同 PR 同步（流水类）**：`docs/PROGRESS.md`、`docs/requirements/REQ-GAP-STATUS.md` 的基线行与任务卡归档也随代码在同一 PR 完成。开 PR 后写入 PR 号（如 `PR #46`），不写合并提交号，由 PR 可查到合并提交。只有合入后才得到的结果（如补做的 HIL）随下一个 PR 补记，不单独开同步 PR。
3. **确无文档影响**：在提交说明加一行 `Doc-Impact: none [<ID>, …] — <理由>`，例如只改日志文字、内部重构不改行为。理由要能让评审判断，不写“无”“小改动”。
4. **ADR 跟随当前设计**：行为变了就在 ADR 原处修订并在修订记录写日期与要点；方向性改变另开 ADR，旧 ADR 状态改为“被 ADR-xxxx 替代”。
5. **废止文档**不删除：顶部加“已废止（日期、提交）→ 现行文档链接”横幅，参照 `docs/web/v2-design-system.md`。
6. **本表本身**：新增模块、协议文档或门禁时同步本表；路径相对仓库根，支持 `*`、`**`；`--self-check` 会拒绝不匹配任何文件的路径。

## 映射表

| ID | 代码路径 | 必须同步（任一） | 需复核（人工） |
| --- | --- | --- | --- |
| `ota` | `RTK_main/main/modules/ota/**` | `RTK_main/docs/adr/ADR-0019-web-ota.md` | `RTK_main/docs/web/ws-protocol.md`、`RTK_main/docs/dev/hil.md` |
| `boot` | `RTK_main/main/app/Boot*`、`RTK_main/main/app/Executors.cpp` | `RTK_main/docs/adr/ADR-0011-data-path-memory.md`、`RTK_main/docs/adr/ADR-0014-runtime-config.md` | `RTK_main/docs/dev/hil.md` |
| `board` | `RTK_main/main/board/**` | `RTK_main/docs/adr/ADR-0015-board-profiles.md`、`README.md` | `RTK_main/docs/hardware/**` |
| `power` | `RTK_main/main/modules/power/**`、`RTK_main/main/modules/indicator/**` | `RTK_main/docs/adr/ADR-0015-board-profiles.md`、`RTK_main/docs/adr/ADR-0020-oled-display.md` | `RTK_main/docs/requirements/REQ-GAP-STATUS.md` |
| `oled` | `RTK_main/main/modules/oled/**` | `RTK_main/docs/adr/ADR-0020-oled-display.md` | `RTK_main/tools/oled_sim/golden/**`、`RTK_main/tools/oled_sim/README.md` |
| `phone-proto` | `RTK_main/components/device_proto/**`、`RTK_main/main/modules/bt_link/**` | `RTK_main/docs/protocol/phone_protocol.md`、`RTK_main/docs/protocol/alarm_protocol.md` | `RTK_main/docs/handoff/sw-2026-12-14/**`、`RTK_main/tools/hil/**`、`ExternalSpeak/main/**` |
| `ext-speaker` | `ExternalSpeak/main/**` | `RTK_main/docs/adr/ADR-0027-external-speaker.md`、`RTK_main/docs/protocol/alarm_protocol.md`、`README.md` | `RTK_main/components/device_proto/**` |
| `web` | `RTK_main/components/web_proto/**`、`RTK_main/main/modules/web/**` | `RTK_main/docs/web/ws-protocol.md`、`RTK_main/docs/web/ws-console.md`、`RTK_main/docs/adr/ADR-0017-wifi-web-config.md`、`RTK_main/docs/adr/ADR-0031-wifi-maint-console.md` | `RTK_main/tools/web_mock/**`、`RTK_main/main/web/app/**` |
| `fence` | `RTK_main/main/modules/fence/**` | `RTK_main/docs/protocol/mqtt_fence_protocol.md`、`RTK_main/docs/protocol/mqtt/**`、`RTK_main/docs/adr/ADR-0026-fence-store-multi-writer.md`、`RTK_main/docs/adr/ADR-0030-mqtt-remote-config.md` | `server/fence-test/protocol/**`、`RTK_main/docs/handoff/wp-fence-srv/**`、`RTK_main/docs/handoff/mqtt-self-hosting/**` |
| `net` | `RTK_main/components/cellular/**`、`RTK_main/main/modules/net/**` | `RTK_main/docs/adr/ADR-0021-cellular-ec600u.md`、`RTK_main/docs/adr/ADR-0024-correction-source-link.md`、`RTK_main/docs/adr/ADR-0025-network-manager-correction-sources.md`、`RTK_main/docs/protocol/mqtt_fence_protocol.md` | `RTK_main/docs/protocol/phone_protocol.md`、`RTK_main/docs/handoff/mqtt-self-hosting/**` |
| `ca` | `RTK_main/main/modules/ca/**` | `RTK_main/docs/protocol/http_ca_verify.md`、`RTK_main/docs/protocol/mqtt/ca3/**` | `RTK_main/docs/handoff/sw-2026-12-08/**`、`RTK_main/docs/handoff/mqtt-self-hosting/**` |
| `settings` | `RTK_main/components/settings/**`、`RTK_main/main/app/SettingsBackend.*` | `RTK_main/docs/adr/ADR-0018-settings-service.md`、`RTK_main/docs/adr/ADR-0030-mqtt-remote-config.md` | `RTK_main/docs/protocol/**`、`RTK_main/docs/web/ws-protocol.md`、`RTK_main/docs/handoff/mqtt-self-hosting/**` |
| `storage` | `RTK_main/components/nvs_store/**`、`RTK_main/main/modules/storage/**` | `RTK_main/docs/adr/ADR-0029-cfg-nvs-layout-v2.md`、`RTK_main/docs/adr/ADR-0022-legacy-partition-migration.md` | — |
| `partition` | `RTK_main/partitions.csv`、`RTK_main/partitions_8mb.csv` | `RTK_main/docs/adr/ADR-0022-legacy-partition-migration.md`、`README.md` | `RTK_main/docs/adr/ADR-0019-web-ota.md` |
| `gnss` | `RTK_main/components/gnss/**`、`RTK_main/main/modules/gnss/**` | `RTK_main/docs/adr/ADR-0010-gnss.md`、`RTK_main/docs/adr/ADR-0012-gnss-receiver-drivers.md`、`RTK_main/docs/adr/ADR-0023-gnss-output-layering.md` | `RTK_main/docs/protocol/phone_protocol.md` |
| `n2k` | `RTK_main/components/n2k/**`、`RTK_main/main/modules/n2k/**` | `RTK_main/docs/adr/ADR-0032-product-provisioning.md`、`README.md` | `RTK_main/docs/adr/ADR-0011-data-path-memory.md`、`RTK_main/docs/adr/ADR-0016-console-profiles.md` |
| `datapath` | `RTK_main/components/stream_demux/**`、`RTK_main/main/modules/rtcm/**` | `RTK_main/docs/adr/ADR-0005-stream-demux-cpp.md`、`RTK_main/docs/adr/ADR-0006-bt-rtcm-integration.md`、`RTK_main/docs/adr/ADR-0011-data-path-memory.md`、`RTK_main/docs/adr/ADR-0024-correction-source-link.md` | — |
| `console` | `RTK_main/main/app/ConsoleRegistration.hpp`、`RTK_main/components/cli/**` | `RTK_main/docs/adr/ADR-0016-console-profiles.md`、`RTK_main/docs/adr/ADR-0009-trace-console.md`、`RTK_main/docs/adr/ADR-0031-wifi-maint-console.md`、`RTK_main/tools/hil/README.md` | `RTK_main/tools/hil/**` |
| `kconfig` | `RTK_main/main/Kconfig.projbuild`、`RTK_main/configs/*.defaults`、`RTK_main/sdkconfig.defaults*` | `README.md`、`RTK_main/docs/adr/**` | `RTK_main/tools/ci/check_kconfig_invariants.py` |
| `gates` | `RTK_main/tools/ci/run_gates.sh`、`RTK_main/tools/ci/arch_lint.py`、`.github/workflows/*.yml` | `RTK_main/AGENTS.md`、`README.md` | `RTK_main/docs/dev/doc-map.md` |
| `fence-srv` | `server/fence-test/protocol/**`、`server/fence-test/src/**` | `server/fence-test/README.md`、`RTK_main/docs/protocol/mqtt/**`、`RTK_main/docs/handoff/wp-fence-srv/**` | `RTK_main/docs/protocol/mqtt_fence_protocol.md`、`RTK_main/docs/handoff/mqtt-self-hosting/**` |
| `cert-lab` | `server/fence-test/cert-lab/diag.py`、`server/fence-test/cert-lab/lab_server.py` | `server/fence-test/README.md` | `RTK_main/docs/tasks/`（归档前复核任务卡） |
