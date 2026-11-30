# W9 网页排版与报文速率

工程为 ESP-IDF 6.1 / ESP32，基线为 `c3bb3c3`，工作分支为 `feat/w9-web-layout`。

## 问题与改动

| 问题 | 实施 | 文件 |
| --- | --- | --- |
| 4G / NTRIP 标签被输入控件挤窄 | 桌面用 10 rem 标签列，输入控件占剩余宽度。480 px 及以下的普通表单行把标签放在控件上方。保存、拉表及选择挂载点共用一个可换行按钮区。 | `main/web/ui/app.css`、`main/web/ui/app.js` |
| Device 信息行、GGA quality gate 表单对齐不一致 | Device 键值与普通表单共用桌面标签宽度和间距。开关保留整行点击区域，手机上的步进控件位于标签下方。 | `main/web/ui/app.css`、`main/web/ui/app.js` |
| NMEA、日志及 RTCM 混排，报文下拉框宽度随内容变化 | 原生 Message rates 折叠区默认关闭，标题汇总可见报文和覆盖数量。按驱动类别生成 NMEA（含 ASCII、二进制日志）和 RTCM 单列。每行固定下拉框宽度，右侧显示应用周期，显式周期偏离默认值时显示圆点。RTCM 仅在基站或智能基站模式可见。 | `main/web/ui/app.css`、`main/web/ui/app.js`、`main/modules/web/WebLogic.*` |
| 页面缺少报文预设 | 恢复默认、Standard 和 Low bandwidth 都用已有的三秒二次确认。恢复默认复用控制台的整表提交。RTCM 预设经现有单条设置逐项确认，界面显示保存进度。 | `main/web/ui/app.js`、`main/modules/web/WebModule.*` |
| 离线预览缺少模式和蜂窝表单数据 | Mock 增加 `--mode rover\|base\|smartbase` 和 `--cellular`，同步协议及恢复默认命令。 | `tools/web_mock/web_mock.py` |
| 目录和恢复命令缺少 W9 回归断言 | 覆盖状态差分和类别字典，复用真实 Web 模块与 Executor，验证接收机应用结论前无成功应答，以及失败后原表保留。 | `tools/main_host_check/WebServerCheck.cpp`、`tools/main_host_check/WebModuleCheck.cpp` |

## WebSocket v1 扩展

- `gnss.catalog` ACK 增加类别字典 `cls: ["nmea","log","rtcm"]`，`rows[name]` 在原四项 `[configured, default, applied, mask]` 后追加类别索引。周期保持毫秒，原周期字典和位图位置保持兼容。UM982 全目录带最长历史覆盖值的主机测试帧为 910 B，上限为 1,024 B。
- `status.gnss.mode` 取 `rover`、`base` 或 `smartbase`。`status.gnss.rtcm_tx` 表示当前处于基站发送状态，页面在模式或发送状态变化时刷新目录。
- `{"t":"cmd","name":"gnss.out.defaults","id":…}` 复用控制台 `gnss out defaults` 的 `packGnssOut(defaults)` 和 `kSetOut`。该命令清除整表覆盖，包括 RTCM。执行器票据携带应用及持久化结果，网页服务端和控制台最多等待 10 s，浏览器等待 11 s。
- `status.gnss.catalog_rev` 和目录 ACK 中的 `catalog_rev` 回传同一 GNSS 目录版本。页面用它识别已读取的输出变更，状态帧晚到时跳过重复查询。

## RTCM 预设

周期单位为秒。仅处理当前驱动目录中的 RTCM 行。

| RTCM 报文 | Standard | Low bandwidth |
| --- | ---: | ---: |
| 1005 | 1 | 10 |
| 1006 | 关 | 关 |
| 1033、1230 | 10 | 10 |
| 1074、1084、1094、1124 | 1 | 2 |
| 1077、1087、1097、1127 | 关 | 关 |

Standard 采用本工程的接收机默认周期表。Low bandwidth 将基站坐标放慢到 10 s，MSM4 放慢到 2 s，其余沿用 Standard，对应 SparkFun ZED 的 RTCM Defaults 和 Low Bandwidth 预设。CM680/UM98x 目录含 1033，F9P 目录含 1230，各型号以目录为准。 [本工程 RTCM 目录常量](../../components/gnss/src/CatalogEntries.hpp)

预设通过现有 `gnss.out.<name>` 按需提交和持久化，跳过已达目标的行。对于隐式默认行，仅在当前正发送 RTCM、已应用周期和默认周期都等于目标时跳过，兼顾已保存的旧基站表。整表命令参数只有 32 B，无法承载完整 RTCM 预设。若其中一条失败，页面停止后续写入并刷新目录，提示已确认的条数。先前确认的条目仍然有效，重试会跳过这些条目。

## 体积

用同一 ESP-IDF 6.1 工具链构建基线及当前工作树，软件配置分别使用 DEV 默认值和 `configs/production.defaults`。

| 项目 | 基线 B | W9 B | 差值 B |
| --- | ---: | ---: | ---: |
| 内联 HTML | 67,020 | 75,547 | +8,527 |
| gzip 网页资源 | 20,983 | 23,293 | +2,310 |
| DEV `rtk_main.bin` | 1,692,912 | 1,696,336 | +3,424 |
| Production `rtk_main.bin` | 1,639,424 | 1,642,912 | +3,488 |

网页 gzip 增量为 2,310 B，低于任务的 4 KiB 增量上限，距离打包器 24 KiB 上限还剩 1,283 B。

## 离线截图

使用 CM680 mock，打开 Message rates 后将 GSA 设为 2 s。基站截图展示 Low bandwidth。五张 PNG 合计 909,769 B。

| 视口 | Rover | Base |
| --- | --- | --- |
| 桌面 1200 px | [1200 × 1682](w9/desktop-rover.png) | [1200 × 1920](w9/desktop-base.png) |
| 手机 390 px | [390 × 3650](w9/mobile-rover.png) | [390 × 4613](w9/mobile-base.png) |
| 手机 360 px，报文区细节 | — | [360 × 1280](w9/detail360-base.png) |

## 验证

| 命令或检查 | 结果 |
| --- | --- |
| `env -u IDF_PYTHON_ENV_PATH IDF_COMPONENT_MANAGER=0 UV_OFFLINE=1 tools/ci/run_gates.sh --base c3bb3c3 --prefix w9` | PASS，46 项通过、0 项失败。含 DEV、Production、追踪关闭、Wi-Fi 关闭、OTA 关闭、无控制台、NONE + Wi-Fi 和两种目标测试固件的零告警构建，以及冻结校验、普通和 ASan/UBSan 主机套件、格式、文档、clang-tidy、运行时白名单与依赖检查。 |
| `ctest --test-dir builds/w9-main_host_check -R '^(gnss_output\|web_(server\|module\|module_portal_off)_check)$' --output-on-failure` | PASS，4/4。 |
| `node --check main/web/ui/app.js`、Python `ast.parse`（`tools/web_mock/web_mock.py`）、`git diff --check` | PASS。 |
| `python3 -I tools/web_mock/pack.py`，分别指定基线 UI 和当前 UI | PASS，两份资源均低于 24 KiB。 |
| 在基线归档执行 `idf.py build`，为 DEV 和 Production 使用独立 sdkconfig | PASS，两份 `rtk_main.bin` 已生成。 |
| `idf.py -B builds/w9-idf size`、`idf.py -B builds/w9-production size` | PASS，分别使用构建时的 sdkconfig 参数。两份固件的实际 bin 字节数见上表。 |
| `node builds/w9-hydrogen-screens.mjs`（Chrome CDP + `web_mock.py --caps-cm680 --cellular --mode <rover\|base> --no-ota`） | PASS，桌面和手机的 rover/base、320/360/410 px 边界、初始折叠和 Enter 展开、13 个蜂窝标签、报文下拉等宽和 Applied 文本边界、GSA 编辑和恢复默认、基站两套预设。 |
| `node builds/w9-hydrogen-preset-failure.mjs`（本地 mock 注入第三项写入失败和随后目录忙应答） | PASS，前两项选择值在批量保存中及目录刷新失败后保持可见，后续写入停止，重开报文区可刷新实际应用值。 |
| P2/CM680 HIL，包括与控制台交叉验证、最低堆 40,960 B 门限 | NOT_RUN，由调度方验收。 |

首次沙箱运行时，LeakSanitizer 无法进行进程检查，lizard 缓存锁无法写入。获准在本地环境复跑，保留原有的泄漏检测与文档检查。门禁日志位于 `builds/w9-logs/` 和 `builds/w9-hydrogen-gates.log`，浏览器日志位于 `builds/w9-hydrogen-screens.log` 和 `builds/w9-hydrogen-preset-failure.log`。

## Hydrogen 复审修复

| 复审项 | 修复与证据 |
| --- | --- |
| M1 执行器票据归属 | `kSetOut` 与 `kPatchOutput` 共用 `applyTicketSeq_` 和 `fw::kDetailDeferred`，由 `tickPendingApply` 确认应用与写盘结果后结单。失败时恢复已保存的配置，并按需安排接收机重配。Web 使用 `settings.poll`，控制台等待同一票据再打印目录。主机测试验证无关命令更新应用序号后，新的 Web 请求仍等自己的结果。 |
| M2 超时对齐 | 采用扩大外层等待上限的方案。GNSS 维护延后最多 2.5 s（含 1.8 s 的 SAVECONFIG 等待），接收机应用最多 5 s，服务端和控制台等待 10 s，为排队、写盘与回执留出 2.5 s。浏览器等待 11 s。GNSS 到达自身期限时恢复已保存的配置并以 timeout 结单。主机测试覆盖延后超时、输出下发超时和服务端等待超时后重试。 |
| m1 控制帧留槽 | `sendGnssCatalog` 在仅剩控制保留槽时返回 busy。主机测试填充非保留槽，验证回包与排空后的目录查询。 |
| m2 批量显示 | 每项确认后更新本地目录配置值和覆盖标记。批量结束刷新失败时显示重试提示。浏览器注入单项失败和目录忙应答，检查已确认值、停止写入和重开刷新。 |
| m3 目录去重 | 首帧 GNSS 状态触发查询，后续目录版本和工作模式变化驱动刷新。设置应答后的主动刷新会读取最新目录版本，随后同版本的周期状态无需补查。Chrome WebSocket 帧计数验证建连、修改一项和恢复默认各发一条目录查询。 |
| m4 窄屏布局 | 480 px 及以下名称独占首行，下拉框与 Applied 放第二行。浏览器在 320、360、390 和 410 px 检查长名称、Applied 不越界和下拉对齐。360 px 细节图见上。 |
| m5 主机覆盖 | 测试增加未就绪返回 unsupported、迟到结单、网页超时重试，以及实际采样从基站自测切到智能基站发送时的 `mode` 和 `rtcm_tx`。 |

冻结清单、ADR、PROGRESS、GNSS 驱动及 NVS 格式均保持基线。实机应用时间和最低堆尚无 HIL 数据。

W9-FINISHED
