# WV2-P2b — Mock 场景扩展与打包脚本加固

先读 `AGENTS.md`、`docs/tasks/WV2-webui-v2.md`、`docs/web/v2-architecture.md` §2/§8、`docs/web/v2-test-plan.md` §2、
`docs/web/ws-protocol.md`、`tools/web_mock/{pack.py,web_mock.py,README*}`、设备端对应实现（`main/modules/web/`、`components/web_proto/`）。

## 写入范围

`tools/web_mock/pack.py`、`tools/web_mock/web_mock.py`（及其 README，如有）、`main/CMakeLists.txt`（仅 pack 日志文案）、
`main/modules/web/WebServer.cpp`（仅 “24 KB” 注释文字，零逻辑改动）、`docs/reports/WV2-P2b-*.md`、`builds/**`。
**不得**写 `main/web/`（P2a 并行在写 `main/web/app/`）。不联网、不装包（只用 Python 标准库）。

## 交付

1. `pack.py`：`MAX_GZIP_BYTES = 64 * 1024`；两处 `re.sub` 改 `re.subn`，替换次数 ≠ 1 时打印错误并返回非 0；docstring 更新。
   `--ui-dir` 指向不含 logo.png 的目录时给出明确错误。保持现有 CLI 与默认输出不变；V1 打包结果字节不变（对比改前 sha256）。
2. `web_mock.py`：
   - `--index <path.gz>`：`GET /` 用该 gzip 文件（`Content-Encoding: gzip`、`Content-Type: text/html; charset=utf-8`、`Cache-Control: no-store`，与 `WebServer.cpp` 一致）。
   - `--scenario <name>`：实现 test-plan §2 表中除 `storage-off`（E2E 侧）与 `telemetry`（P5a）外的全部场景，确定性、无随机。
     需要“指定键”的场景用 `--scenario-key <key>`（默认 `gnss.rate`）。时间相关场景（caps-change 20 s、disconnect 30 s、reconnect 5 s）
     增加 `--scenario-delay-s` 便于测试缩短。错误码必须是设备真实码：WS 见 `ws-protocol.md` §5；OTA 见 `main/modules/web/WebOtaReply.hpp:23–51` 与 `WebOta.cpp:576`；
     unlock 失败为 `bad_value`；蜂窝 caps 为单独帧 `{"t":"caps","cellular":true,"caps":{…}}`（`WebLogic.cpp:350–366`）。核对 mock 现有行为是否与此一致，不一致按设备修正并在报告列出。
   - `--list-scenarios` 打印场景名与一句说明。
   - `--selftest`：保留现有断言，每个新场景至少一条断言。
3. `main/CMakeLists.txt:48` 附近日志与 `WebServer.cpp` 中 “≤ 24 KB/24KB” 注释改为 64 KiB。
4. 报告 `docs/reports/WV2-P2b-mock-pack.md`：改动清单、mock 与设备不一致的修正、场景表（名称/行为/对应设备代码:行号）、命令及 PASS/FAIL/NOT_RUN。
   必跑：`python3 tools/web_mock/web_mock.py --selftest`、`python3 tools/web_mock/pack.py`（V1 字节不变）、
   `node tools/web_mock/e2e_ota_ui.mjs`（仍应通过）、`python3 -m py_compile`。

## 规则

注释中文；Python 新函数写 docstring。不要 git commit / push，不要烧录。最后一行写 `WV2-P2b FINISHED`。
