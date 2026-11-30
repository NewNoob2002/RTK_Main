# WV2-P2b Mock 场景与打包脚本

基线为 `527c62b`。V1 页面压缩前为 67,020 B，gzip 为 20,983 B，占 64 KiB 预算的 32.0%。改前、改后及两种固件构建嵌入的 gzip 逐字节相同，SHA-256 为 `d7177966cbf5db30c1f4a13e7a95bfa94f87137de108f0e6cea87b69cfbdbd6e`。

## 改动清单

- 打包器将上限设为 65,536 B，检查 CSS 和 JS 入口各替换一次。入口缺失或重复、`logo.png` 缺失或压缩后超限时退出 1，并在发布输出前报错。沿用原有 CLI 和产物路径。[pack.py](../../tools/web_mock/pack.py)
- Mock 增加 `--index`、`--scenario`、`--scenario-key`、`--scenario-delay-s` 和 `--list-scenarios`。28 个场景使用固定数据、固定时序和有序错误循环，自检覆盖各场景及 gzip 首页。[web_mock.py](../../tools/web_mock/web_mock.py)
- 固件构建差异为一处打包日志和两处大小注释，文案统一为 64 KiB。[main/CMakeLists.txt:48](../../main/CMakeLists.txt#L48) · [WebServer.cpp:45](../../main/modules/web/WebServer.cpp#L45) · [WebServer.cpp:469](../../main/modules/web/WebServer.cpp#L469)

## 与设备对齐

- 打包首页直接返回 gzip 字节，携带 `Content-Encoding: gzip`、`Content-Type: text/html; charset=utf-8` 和 `Cache-Control: no-store`。保留 Host 规范化重定向。[WebServer.cpp:449–470](../../main/modules/web/WebServer.cpp#L449)
- 蜂窝场景按 `hello → caps(cellular:true) → config → status` 同步。普通 caps 和蜂窝能力分帧。蜂窝文本取值域使用 `maxLen`，口令回读使用空 `value` 与 `set` 标记。源表成功回 `mounts`，未注册时回 `failed`。[WebModule.cpp:352–407](../../main/modules/web/WebModule.cpp#L352) · [WebModule.cpp:692–715](../../main/modules/web/WebModule.cpp#L692) · [WebLogic.cpp:203–225](../../main/modules/web/WebLogic.cpp#L203) · [WebLogic.cpp:350–376](../../main/modules/web/WebLogic.cpp#L350) · [WebLogic.cpp:457–474](../../main/modules/web/WebLogic.cpp#L457)
- 错误工厂口令统一返回 `bad_value` 并清除该连接的解锁状态。`--force-err` 按原帮助文案作用于 `set` 和 `cmd`。[WebModule.cpp:620–628](../../main/modules/web/WebModule.cpp#L620)
- 请求解析对越界整数 ID 返回 `id:0 / bad_value`，缺字段、字段类型错误和未知请求类型返回 `id:0 / bad_json`。保留原有断言的覆盖范围，更新两条越界 ID 的预期，并补充类型错误和未知请求类型的断言。真实超长输入仍以 1009 关闭 WS。[Request.cpp:232–244](../../components/web_proto/src/Request.cpp#L232) · [Request.cpp:341–460](../../components/web_proto/src/Request.cpp#L341) · [WebModule.cpp:911–915](../../main/modules/web/WebModule.cpp#L911) · [WebServer.cpp:570–573](../../main/modules/web/WebServer.cpp#L570)
- GNSS 状态的型号与报文目录同步，默认 UM980，CM680 配置仍显示 CM680。OTA 现有九种错误的 HTTP 状态及回滚 `409 no_valid_other` 与设备一致，场景复用已有上传处理路径。`ota-info-fail` 使用设备的 `500 flash` 应答。[WebModule.cpp:248–260](../../main/modules/web/WebModule.cpp#L248) · [WebLogic.cpp:303–309](../../main/modules/web/WebLogic.cpp#L303) · [WebOtaReply.hpp:23–54](../../main/modules/web/WebOtaReply.hpp#L23) · [WebOta.cpp:500–512](../../main/modules/web/WebOta.cpp#L500) · [WebOta.cpp:560–576](../../main/modules/web/WebOta.cpp#L560)

## 场景

| 场景 | 行为 | 对应设备代码 |
| --- | --- | --- |
| `normal` | 默认页面和 WS 同步，状态每秒推送 | [WebModule.cpp:352–407](../../main/modules/web/WebModule.cpp#L352)、[946–986](../../main/modules/web/WebModule.cpp#L946) |
| `nofix` | `fix=none`，省略 `hacc_mm` | [WebLogic.cpp:157–160](../../main/modules/web/WebLogic.cpp#L157)、[WebModule.cpp:162–175](../../main/modules/web/WebModule.cpp#L162) |
| `single` | `fix=single`，精度 2200 mm | [WebLogic.cpp:169–174](../../main/modules/web/WebLogic.cpp#L169)、[WebModule.cpp:170–174](../../main/modules/web/WebModule.cpp#L170) |
| `float` | `fix=float`，精度 180 mm | [WebLogic.cpp:165–166](../../main/modules/web/WebLogic.cpp#L165)、[WebModule.cpp:170–174](../../main/modules/web/WebModule.cpp#L170) |
| `fixed` | `fix=fixed`，精度 12 mm | [WebLogic.cpp:163–164](../../main/modules/web/WebLogic.cpp#L163)、[WebModule.cpp:170–174](../../main/modules/web/WebModule.cpp#L170) |
| `limited` | 缺星座和截止角能力，无蜂窝帧，目录只含 GGA/RMC | [WebLogic.cpp:230–260](../../main/modules/web/WebLogic.cpp#L230)、[303–347](../../main/modules/web/WebLogic.cpp#L303) |
| `caps-change` | 连接后默认 20 秒推送普通 caps，缩减速率集合并保留当前速率 | [WebModule.cpp:869–896](../../main/modules/web/WebModule.cpp#L869)、[WebLogic.cpp:350–365](../../main/modules/web/WebLogic.cpp#L350) |
| `gnss-fail` | GNSS 组只包含 `state=failed` | [WebLogic.cpp:88–109](../../main/modules/web/WebLogic.cpp#L88)、[151–154](../../main/modules/web/WebLogic.cpp#L151) |
| `cell-offline` | `phase=register`、CSQ 99、IP 为 `--` | [WebLogic.cpp:431–440](../../main/modules/web/WebLogic.cpp#L431)、[NetStatusText.hpp:28–35](../../main/def/NetStatusText.hpp#L28) |
| `ntrip-fail` | 4G 就绪，`ntrip=error` | [WebLogic.cpp:431–440](../../main/modules/web/WebLogic.cpp#L431)、[NtripClient.cpp:391–407](../../components/cellular/src/NtripClient.cpp#L391) |
| `ack-timeout` | 目标键无 ACK，其余请求继续处理 | [WebModule.cpp:815–855](../../main/modules/web/WebModule.cpp#L815) |
| `ack-late` | 目标键 ACK 延迟 4 秒，同时处理其它请求 | [WebLogic.cpp:445–454](../../main/modules/web/WebLogic.cpp#L445) |
| `ack-error` | 目标键循环返回 `bad_json`、`too_long`、`unknown_key`、`bad_value`、`locked`、`busy`、`unsupported`、`failed`、`timeout` | [Error.cpp:12–29](../../components/web_proto/src/Error.cpp#L12) · [WebLogic.cpp:445–454](../../main/modules/web/WebLogic.cpp#L445) |
| `save-fail` | `cmd save` 回 `failed` | [WebModule.cpp:656–660](../../main/modules/web/WebModule.cpp#L656)、[829–855](../../main/modules/web/WebModule.cpp#L829) |
| `save-timeout` | `cmd save` 无应答 | [WebModule.cpp:656–660](../../main/modules/web/WebModule.cpp#L656)、[832–844](../../main/modules/web/WebModule.cpp#L832) |
| `disconnect` | 默认 30 秒后断开全部 WS，随后拒绝升级 | [WebServer.cpp:598–611](../../main/modules/web/WebServer.cpp#L598)，计时为 Mock 注入 |
| `reconnect` | 默认 30 秒断开，离线 5 秒后恢复握手并重新同步 | [WebModule.cpp:352–407](../../main/modules/web/WebModule.cpp#L352)，计时为 Mock 注入 |
| `table-ok` | 源表返回 `Office`、`Field` | [WebLogic.cpp:457–474](../../main/modules/web/WebLogic.cpp#L457) |
| `table-empty` | 源表成功，`mounts:[]` | [WebLogic.cpp:457–474](../../main/modules/web/WebLogic.cpp#L457) |
| `table-timeout` | 源表无应答，其余请求继续处理 | [WebModule.cpp:718–739](../../main/modules/web/WebModule.cpp#L718) |
| `table-error` | 轮流回 `failed`、`busy` | [WebModule.cpp:692–712](../../main/modules/web/WebModule.cpp#L692)、[742–748](../../main/modules/web/WebModule.cpp#L742) |
| `ota-ok` | 有效镜像上传返回版本及重启延时，随后切槽并断开 WS | [WebOta.cpp:535–557](../../main/modules/web/WebOta.cpp#L535)、[WebModule.cpp:558–571](../../main/modules/web/WebModule.cpp#L558) |
| `ota-fail` | 有效镜像上传依次注入 `busy`、`state`、`length`、`too_large`、`bad_image`、`validate`、`timeout`、`aborted` 和 `flash`。回滚回 `409 no_valid_other` | [WebOtaReply.hpp:23–54](../../main/modules/web/WebOtaReply.hpp#L23)、[WebOta.cpp:575–576](../../main/modules/web/WebOta.cpp#L575) |
| `ota-stall` | 复用上传限速，默认模拟每秒读取 1 B，合法镜像超过总时限 | [WebOta.cpp:524–540](../../main/modules/web/WebOta.cpp#L524)、[WebOtaReply.hpp:48–49](../../main/modules/web/WebOtaReply.hpp#L48) |
| `ota-busy` | 上传和回滚均回 `409 busy` | [WebOta.cpp:528–536](../../main/modules/web/WebOta.cpp#L528)、[564–573](../../main/modules/web/WebOta.cpp#L564) |
| `ota-info-fail` | `GET /ota/info` 回 `500 flash` | [WebOta.cpp:500–512](../../main/modules/web/WebOta.cpp#L500) |
| `factory-locked` | 正确或错误口令都回 `bad_value`，SN 写入回 `locked` | [WebModule.cpp:620–628](../../main/modules/web/WebModule.cpp#L620) · [WebLogic.cpp:265–275](../../main/modules/web/WebLogic.cpp#L265) |
| `invalid` | 首屏后注入非 JSON、未知帧及分组、错误字段类型、超长文本和 HTML 字符串，文本帧维持 1024 B 上限 | 合法状态帧见 [WebLogic.cpp:410–442](../../main/modules/web/WebLogic.cpp#L410)，注入见 [测试计划 §2](../web/v2-test-plan.md#L39) |

ACK 场景的目标键默认为 `gnss.rate`。定时事件从首个 WS 连接起算。`--scenario-delay-s` 同时覆盖 `reconnect` 的断开前等待和离线期。断开和恢复在单次 Mock 进程内各发生一次。WS、源表和 OTA 的错误序列按对应请求推进，到末尾后循环。`too_long` ACK、静默超时和异常帧是前端测试注入。设备收到实际超长 WS 输入时发送 1009，设备处理保存及源表超时可返回 `timeout`。设备常规 GNSS 帧也编码 `fix`，而 `gnss-fail` 采用测试计划指定的单字段帧。[WebServer.cpp:570–573](../../main/modules/web/WebServer.cpp#L570) · [WebModule.cpp:732–736](../../main/modules/web/WebModule.cpp#L732) · [WebModule.cpp:832–844](../../main/modules/web/WebModule.cpp#L832) · [WebLogic.cpp:88–109](../../main/modules/web/WebLogic.cpp#L88)

## 验证

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `python3 tools/web_mock/web_mock.py --selftest` | PASS | 原 HTTP、WS、OTA 断言及 28 个场景、gzip 首页均通过 |
| `python3 tools/web_mock/web_mock.py --selftest --caps-cm680` | PASS | CM680 目录及周期选项的原回归断言通过 |
| `python3 tools/web_mock/pack.py`，`cmp`，`sha256sum` | PASS | 基线与新 gzip 均为 20,983 B，逐字节及哈希相同 |
| `node tools/web_mock/e2e_ota_ui.mjs` | PASS | `ALL E2E UI TESTS PASSED`，含九种 OTA 注入码、上传停滞、回滚及重启 |
| `python3 -m py_compile tools/web_mock/pack.py tools/web_mock/web_mock.py` | PASS | `PYTHONPYCACHEPREFIX` 指向 `builds/WV2-P2b/pycache` |
| `python3 tools/web_mock/web_mock.py --list-scenarios` | PASS | 列出 28 项，每项附行为说明 |
| `pack.py --ui-dir <夹具> --out <产物>` | PASS | 六项负例均退出 1，包括缺失或重复的 CSS/JS、缺失 logo、81,947 B gzip 超限。均未写出产物 |
| `web_mock.py --index builds/w4-pack/index.html.gz --scenario caps-change --scenario-delay-s 0.01 --port 0` | PASS | 回环 HTTP 检查 200、三个指定头及响应体字节 |
| ESP-IDF v6.1 `idf.py -B builds/WV2-P2b/idf -D SDKCONFIG=… build` | PASS | 构建成功，0 条编译器 warning。10 条 CMake 配置警告与 [P0 基线](../../builds/wv2-p0-ref/build-size.log) 逐条一致 |
| ESP-IDF v6.1 `idf.py -B builds/WV2-P2b/idf-trace-off -D SDKCONFIG=… -D SDKCONFIG_DEFAULTS=… build` | PASS | 使用 `CONFIG_RTK_TRACE_ENABLE=n`，构建成功，0 条编译器 warning。两份固件内嵌 gzip 均通过 `cmp` |
| `idf.py -B builds/WV2-P2b/idf size` | PASS | IRAM 119,711 B、DRAM 99,059 B、映像 1,692,798 B，均与 P0 基线相同。[size 日志](../../builds/WV2-P2b/idf-size.log) |
| `cmake -S <目录> -B <构建目录> -G Ninja`，`cmake --build`，`ctest --test-dir <构建目录> --output-on-failure` | PASS | 13 套普通构建及 13 套 ASan/UBSan 复跑均通过，详见下文 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/WV2-P2b/idf` | PASS | `G7b PASS`。[门禁日志](../../builds/WV2-P2b/g7b.log) |
| `sha256sum -c docs/frozen.sha256` | PASS | 161 个冻结项通过。[校验日志](../../builds/WV2-P2b/frozen.log) |
| `clang-format --style=file --dry-run --Werror main/modules/web/WebServer.cpp`，`git diff --check` | PASS | 格式及空白检查通过 |
| `python3 -I tools/doc_check/doc_check.py --base 527c62b` | PASS | 直接使用本机缓存中的 lizard 1.26.0，1 个改动函数合格 |
| Playwright、真机 HIL 及合并门禁 `tools/ci/run_gates.sh` | NOT_RUN | 分属后续前端与 Architect 验收阶段 |

主机套件涵盖 `host`、`app_fw`、`services`、`stream_demux`、`bt_reconnect`、`cli`、`gnss`、`nvs_store`、`main_host_check`、`t13_host_check`、`web_proto`、`ota` 及同时启用 COMNAV 和 UBLOX 的 GNSS 构建。测试日志位于 `builds/WV2-P2b/`。首次默认沙箱运行时，Mock 两项回环测试受 socket 权限限制，ASan/UBSan 受 LeakSanitizer 的 ptrace 限制。按运行时审批复跑后全部通过，保留完整 sanitizer 检查。

测试计划将 `storage-off` 归于前端 E2E，将 `telemetry` 归于 P5a。设备实际运行、无线重连与升级仍待 HIL 验证。

## 评审修复

| 评审项 | 修复与自检断言 |
| --- | --- |
| M-1 | `invalid` 的 GNSS 状态持续使用相同的 HTML 测试文本。自检在注入帧之后读取两轮正常心跳，逐一核对 `model` 和 `fw`。 |
| M-2 | `ntrip.host` 仅接受 ASCII 字母、数字、点和连字符，`ntrip.user` 禁止冒号，`net.apn`、`net.user` 和 `net.pass` 禁止双引号及反斜杠。自检对五个键分别验证非法值回 `bad_value`、合法值可写，以及密码只回读空值与 `set` 标记。[Registry.cpp:1101–1120](../../components/settings/src/Registry.cpp#L1101) |
| M-3 | `ota-fail` 和 `ota-busy` 在 `/ota/info` 预置另一槽版本 `0.0.9-mock`，使 UI 可以发起回滚。`ota-fail` 保留该测试版本，覆盖读取有效镜像头后再注入上传失败的路径。自检检查两种场景的初始版本、`ota-fail` 全部上传错误后的版本，并断言回滚分别返回 `409 no_valid_other` 和 `409 busy`。 |
| M-4 | `caps-change` 通过 `get` 读取速率能力。自检覆盖与 `--gnss-none` 的组合，断言到期后收到下一轮 `probing` 状态心跳。 |
| M-5 | `--index` 模式下，三个 V1 散文件路径进入门户重定向。自检校验 302、规范首页 `Location`、`no-store` 和空响应体，并检查 gzip 首页、favicon、OTA 信息和 WS 路由。默认 V1 静态模式继续由原有 HTTP 自检覆盖。[WebServer.cpp:488–492](../../main/modules/web/WebServer.cpp#L488) |

| 复跑命令 | 结果 |
| --- | --- |
| `python3 tools/web_mock/web_mock.py --selftest` | PASS，28 个场景及五项评审断言通过 |
| `python3 tools/web_mock/web_mock.py --selftest --caps-cm680` | PASS，CM680 回归及场景断言通过 |
| `node tools/web_mock/e2e_ota_ui.mjs` | PASS，`ALL E2E UI TESTS PASSED` |
| `python3 -m py_compile tools/web_mock/pack.py tools/web_mock/web_mock.py` | PASS，缓存写入 `builds/WV2-P2b/pycache` |
| `sha256sum -c --quiet docs/frozen.sha256`，`git diff --check` | PASS |
| V2 Playwright E-23、E-28 | NOT_RUN，归属后续前端验收 |
