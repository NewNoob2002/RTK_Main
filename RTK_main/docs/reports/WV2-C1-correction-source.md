# WV2-C1 差分来源与承载

工作树分支 `wv2/c1-corr`，任务基线 `22f7658ff9dbd02ca4ba56ecfe98eebaf33944da`。构建目标为 ESP-IDF 6.1、`esp32`。日志位于 `builds/WV2-C1-logs/`。

## 实现

| 文件 | 改动 |
| --- | --- |
| `components/cellular/include/cellular/RtcmArbiter.hpp`、`components/cellular/src/RtcmArbiter.cpp` | 为两路数据记录最近通过仲裁的时刻、有效性与新鲜状态。按现有 5 s 窗口计算显示龄期。保持 3 s 去抖、强制模式和 NVS 格式。 |
| `components/web_proto/include/web_proto/Writer.hpp`、`components/web_proto/src/Writer.cpp` | 为 `age_ms` 和累计计数增加 uint32 编码，覆盖 `4294967295`。 |
| `main/modules/web/WebLogic.{hpp,cpp}`、`main/modules/web/WebModule.cpp` | 复用 GNSS 发布快照和 1 Hz 状态组差分。`corr.links` 随普通能力对象发布。P2 发布 `bt`、`cell`，无蜂窝 RTCM 板发布 `bt`。无近期数据时发 `active=none`、`link=none` 并省略 `age_ms`。 |
| `main/modules/oled/OledModule.cpp`、`main/modules/oled/OledRender.cpp` | `SRC` 根据相同快照显示 `4G NTRIP`、`BT APP` 或 `--`。 |
| `test/cellular/TestRtcmArbiter.cpp`、`tools/main_host_check/WebServerCheck.cpp`、`tools/main_host_check/OledUiCheck.cpp` | 验证首次接收、拒收隔离、时钟回绕、龄期边界、能力差异、状态组替换、帧上限与 OLED 像素。 |
| `main/web/app/src/core/protocol.ts`、`main/web/app/tests/unit/{protocol,store}.test.ts`、`main/web/ui/app.js` | 解码差分状态和能力，用现有 store 的组替换和能力合并逻辑保存数据，重新生成固件内置 JS。网页页面沿用现状。 |
| `tools/web_mock/web_mock.py` | 所有场景发布首次差分状态，再按变化发送。新增 `corr-phone`、`corr-none`，并覆盖蜂窝 NTRIP 开流。 |
| `docs/web/ws-protocol.md`、`docs/adr/ADR-0024-correction-source-link.md` | 记录 v1 增量字段、板级承载、手簿上游边界与 Wi-Fi STA、电台扩展方式。 |

两路仍有历史数据时，优先显示仲裁选中的新鲜来源。若该来源尚未收到或已过期，则显示另一仍新鲜的来源。`mode` 表示当前生效的仲裁模式。`rx` 统计通过来源仲裁的字节，`drop` 统计被来源或基站模式拒绝的块。数据进入管道和写到 GNSS UART 仍沿用各自的统计。状态读取继续使用现有短锁，任务与定时器配置沿用现状。

OLED 面板宽 128 px。`SRC` 在 82 px 的右侧列表中有 49 px 的可用值区，6 px 字体下 `4G NTRIP` 占 48 px，`BT APP` 占 36 px。宿主像素用例逐列核对了两个标签和 `--`，并确认最长标签无需跑马灯。

WebSocket 帧上限维持 1,024 B。`corr` 含分隔逗号最多增加 132 B，取最长枚举名、4 位龄期和三个 10 位 uint32 计数。宿主压力帧覆盖满白名单、控制字符转义和长数值，实际从 891 B 增至 1,023 B。能力压力用例测得带蜂窝承载的普通 `caps` 帧 835 B，独立蜂窝设置能力帧 403 B，无蜂窝 `hello` 帧 963 B。

## 验证

对每个宿主目录执行了 `cmake -S <目录> -B builds/WV2-C1-<名称> -G Ninja`、`cmake --build builds/WV2-C1-<名称>` 和 `ctest --test-dir builds/WV2-C1-<名称> --output-on-failure`。ASan/UBSan 目录追加 `-asan`，使用 `AGENTS.md` 中指定的编译、链接参数。两种全驱动 GNSS 构建均传入 `-DRTK_GNSS_DRV_COMNAV=ON -DRTK_GNSS_DRV_UBLOX=ON`。

| 宿主目录 | 普通 | ASan/UBSan |
| --- | --- | --- |
| `tools/main_host_check` | PASS 236/236 | PASS 236/236 |
| `test/cellular` | PASS 5/5 | PASS 5/5 |
| `test/web_proto` | PASS 3/3 | PASS 3/3 |
| `test/host` | PASS 7/7 | PASS 7/7 |
| `test/app_fw` | PASS 8/8 | PASS 8/8 |
| `test/services` | PASS 7/7 | PASS 7/7 |
| `test/stream_demux` | PASS 4/4 | PASS 4/4 |
| `test/bt_reconnect` | PASS 1/1 | PASS 1/1 |
| `test/cli` | PASS 3/3 | PASS 3/3 |
| `test/gnss` | PASS 9/9 | PASS 9/9 |
| `test/gnss` 全驱动 | PASS 10/10 | PASS 10/10 |
| `test/nvs_store` | PASS 29/29 | PASS 29/29 |
| `test/settings` | PASS 2/2 | PASS 2/2 |
| `test/ota` | PASS 1/1 | PASS 1/1 |
| `tools/t13_host_check` | PASS 48/48 | PASS 48/48 |

ASan/UBSan 在沙箱内首次运行时，LeakSanitizer 无法检查测试进程。经批准后直接对同一批二进制复跑 `ctest`，每种构建合计 373 项通过，保留了 leak 检查。`ctest --test-dir builds/WV2-C1-host -V -R '^(web_server_check|oled_ui_check)$'` 单独复跑通过，输出帧尺寸见 `focused-host.log`。

固件使用本机 `~/esp/esp-idf/export.sh`，设置 `IDF_PYTHON_ENV_PATH=~/.espressif/python_env/idf6.1_py3.13_env` 和 `IDF_COMPONENT_MANAGER=0`。首次配置传入 `-DSDKCONFIG` 将生成配置放入对应构建目录，之后实际复跑了任务卡中的 `idf.py -B builds/WV2-C1 build`。

| 命令 | 结果 |
| --- | --- |
| `. ~/esp/esp-idf/export.sh && idf.py -B builds/WV2-C1 build` | PASS。`rtk_main.bin` 为 1,724,416 B。最小 app 分区 1,966,080 B，剩余 241,664 B（IDF 报 12%）。 |
| `idf.py -B builds/WV2-C1-trace-off -DSDKCONFIG="$PWD/builds/WV2-C1-trace-off/sdkconfig" -DSDKCONFIG_DEFAULTS='sdkconfig.defaults;builds/WV2-C1-trace-off/trace_off.defaults' build` | PASS。附加配置文件设置 `CONFIG_RTK_TRACE_ENABLE=n`。镜像 1,703,616 B，剩余 262,464 B（IDF 报 13%）。 |
| `idf.py -B builds/WV2-C1 -DSDKCONFIG="$PWD/builds/WV2-C1/sdkconfig" size` | PASS。`Total image size: 1724302 bytes`，IRAM 剩余 11,361 B，DRAM 剩余 25,489 B。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/WV2-C1` | PASS。`G7b PASS`，扫描 164 个自有目标文件，未定义 `__cxa_guard` 引用 0 个。 |
| `sha256sum -c docs/frozen.sha256` | PASS。清单内 161 项全部通过。 |
| `clang-format --style=file --dry-run --Werror`（全部改动的 C++ 文件） | PASS。 |
| `python3 -I tools/doc_check/doc_check.py --base 22f7658ff9dbd02ca4ba56ecfe98eebaf33944da` | PASS。借助本机已有的 lizard 1.26.1，17 个改动函数，0 个不合格。 |
| `git diff --check` | PASS。 |

两种固件全量构建均无编译器 `warning:`。配置阶段各有 10 条 CMake 警告，涉及 SDK 的 `ExternalProject` 策略与组件私有 include，详见 `idf-build.log`、`idf-trace-off.log`。

| 命令 | 结果 |
| --- | --- |
| `npm run typecheck lint check:cycles test` | FAIL。按任务卡原文执行时，npm 将后续词传给 `typecheck`，`tsc` 报 `TS5042`。以下四个脚本已逐项运行。 |
| `npm run typecheck` | PASS。生产和测试 TS 配置均通过。 |
| `npm run lint` | PASS。`PASS: TypeScript source restrictions`。 |
| `npm run check:cycles` | PASS。`PASS: source dependency directions and cycles`。 |
| `npm run test` | PASS。17 个文件、149 项测试通过，含 8 项真实 WebSocket 集成测试。首次在沙箱内受 `listen EPERM` 限制，经批准后的首次复跑与宿主构建并行时有 3 项 UI 用例超时，构建结束后复跑全部通过。 |
| `npm run build:ui && npm run check:dist` | PASS。gzip 50,916 B / 65,536 B，五项产物与独立构建逐字节相同。 |
| `python3 tools/web_mock/web_mock.py --selftest` | PASS。首次沙箱执行无法创建回环套接字，经批准后通过全部 33 个场景、gzip 首页、HTTP/WS 握手、协议示例、错误码、1009 关闭与 OTA。 |

## 偏离与未验证项

- 任务要求修改 `RtcmArbiter.hpp`、扩展 JSON 编码并更新协议文档。相关公共头和协议文档属于 `AGENTS.md` 的通用冻结范围，需要 Architect 验收。现有校验清单未收录这些文件，清单本身保持原样。
- 拆分本地提交 `BLOCKED`。沙箱中的 `git add` 因共享 Git 元数据下的 `index.lock` 只读而失败。自动审批以 `AGENTS.md` 禁止 `git commit`、操作会写入共享 Git 元数据为由拒绝了申请。分支仍指向任务基线，改动保存在工作树，暂存区为空。
- 硬件验证 `NOT_RUN`。未连接串口、烧录或改动设备。未推送或合并。

FINISHED
