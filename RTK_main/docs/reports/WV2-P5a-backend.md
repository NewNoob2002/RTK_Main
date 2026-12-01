# WV2-P5a 遥测后端

分支 `wv2/p5-telemetry`。任务基线 `3e45247`，实现前 HEAD 为 `2778d6e`。目标为 ESP32，使用本机 `~/esp/esp-idf` 的 ESP-IDF v6.1。

## 改动

| 文件 | 内容 |
| --- | --- |
| `main/modules/web/WebLogic.{hpp,cpp}` | `buildSatsFrame` 按快照顺序打包卫星项，使用小写十六进制和 uint32 龄期饱和。`buildPosFrame` 以整数格式化 9 位小数经纬度，根据定位有效性和已有未知标记省略字段。两者写入调用方缓冲，失败返回 0。`hello` 和普通 `caps` 发布 `tele` 能力。 |
| `main/modules/web/WebModule.{hpp,cpp}` | `tele.on/off` 与普通 ACK，按连接代号保存订阅。1 s 节拍先处理 `status`，再按 TX 槽位选择遥测接收者，无订阅时跳过快照读取与编码。每种帧每节拍最多编码一次，复用 `klinkEncodeFrame`。无新增任务或堆分配调用。 |
| `tools/main_host_check/WebServerCheck.cpp` | 校验十六进制字节布局、经纬度精度、未知字段、省略规则、时间回绕、饱和及输出缓冲边界。 |
| `tools/main_host_check/WebModuleCheck.cpp` | 经过真实 WS 请求路径验证默认未订阅、幂等、退订、断开后 fd 复用、再次订阅、控制帧预留和单槽轮换。 |
| `docs/web/ws-protocol.md` | 按任务授权起草冻结协议的 §8，已标注“待 Architect 签字”。 |

## 帧长与固件大小

| 产物或用例 | 字节数 | 证据 |
| --- | ---: | --- |
| `sats` 最大帧 | 802 | 63 颗卫星，`d` 为 756 字符，龄期 2147483647 ms。 |
| `pos` 最大帧 | 321 | 主机夹具使用完整字段及其整数类型边界，坐标夹具覆盖 `INT64_MIN`。 |
| GNSS `hello` / 蜂窝板 `hello` 夹具 | 985 / 992 | 含扩展 `caps.tele` 和 32 字符固件版本。四种帧均在 1024 B 限额内。 |
| `builds/WV2-P5/rtk_main.bin` | 1,736,160 | 实现前 1,732,736 B，增加 3,424 B。应用分区 1,966,080 B，剩余 229,920 B。 |
| `builds/WV2-P5-trace-off/rtk_main.bin` | 1,715,344 | `CONFIG_RTK_TRACE_ENABLE=n`。 |

`idf.py size` 报告镜像 1,736,042 B，Flash Code 1,233,324 B，Flash Data 329,068 B，DRAM 99,091 B。按 `cpp_cost.py diff` 的 ELF 统计，`text` 增加 3,260 B，`data` 增加 160 B，`bss` 增加 0 B。Xtensa `-fstack-usage` 报告卫星与定位编码函数各使用 1,184 B、1,200 B 的静态栈帧。

## 验证

普通与 ASan/UBSan 构建均使用 CMake 和 Ninja，路径为 `builds/WV2-P5-<名称>` 和 `builds/WV2-P5-<名称>-asan`。ASan/UBSan 的 C++ 参数按项目约定关闭 vptr 检查，保留 LeakSanitizer。沙箱内首次执行时 LeakSanitizer 无法检查进程。对同一批构建产物在沙箱外执行 `ctest --test-dir builds/WV2-P5-<名称>-asan --output-on-failure`，全部通过。主机日志在 `builds/WV2-P5-logs/`，ASan/UBSan 成功日志以 `-asan-rerun.log` 结尾。

| 检查 | 普通 | ASan/UBSan |
| --- | --- | --- |
| `test/host` | PASS 7/7 | PASS 7/7 |
| `test/app_fw` | PASS 8/8 | PASS 8/8 |
| `test/services` | PASS 7/7 | PASS 7/7 |
| `test/stream_demux` | PASS 4/4 | PASS 4/4 |
| `test/bt_reconnect` | PASS 1/1 | PASS 1/1 |
| `test/cli` | PASS 3/3 | PASS 3/3 |
| `test/gnss` | PASS 9/9 | PASS 9/9 |
| `test/gnss` 全驱动（ComNav、u-blox 显式开启） | PASS 10/10 | PASS 10/10 |
| `test/nvs_store` | PASS 29/29 | PASS 29/29 |
| `test/web_proto` | PASS 3/3 | PASS 3/3 |
| `test/settings` | PASS 2/2 | PASS 2/2 |
| `test/ota` | PASS 1/1 | PASS 1/1 |
| `test/cellular` | PASS 5/5 | PASS 5/5 |
| `tools/main_host_check`（含 OLED 无窗口检查） | PASS 236/236 | PASS 236/236 |
| `tools/t13_host_check` | PASS 48/48 | PASS 48/48 |
| 合计 | PASS 373/373 | PASS 373/373 |

| 命令或检查 | 结果 |
| --- | --- |
| `. ~/esp/esp-idf/export.sh && idf.py -B builds/WV2-P5 build` | PASS，构建日志无 `warning:`。 |
| `idf.py -B builds/WV2-P5 size` | PASS，尺寸见上表。 |
| `idf.py -B builds/WV2-P5-trace-off` 配置独立 `SDKCONFIG` 和 trace-off defaults 后 `build` | PASS，构建日志无 `warning:`。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/WV2-P5` | PASS。 |
| `sha256sum -c --quiet docs/frozen.sha256` | PASS。协议 §8 是本任务显式授权的草稿，清单未列该协议文件。 |
| `clang-format --style=file --dry-run --Werror` 与 `git diff --check` | PASS，格式检查含项目 G5。 |
| `python3 -I tools/doc_check/doc_check.py --base 3e45247` | PASS，复跑时将本机缓存的 `lizard` 1.26.1 加入 PATH，11 个函数合格。 |
| 启动真机、实测 WS 调度与栈水位 | NOT_RUN，本次验证止于主机检查和固件构建。 |

## 待确认

- `status` 优先且 TX 保留两个控制槽。可用槽仅一个时，订阅者的遥测帧会分散到不同节拍。若状态帧持续占满所有非控制槽，遥测可连续跳过。实际多会话推送频率和 kLink 栈水位待真机测量。
- 定位快照对 UTC、速度与航向缺少独立的有效标记。有效 GGA 若缺少对应源字段，快照中的零值或最近值可被编码。定位与卫星表通过零时间戳表示未发布，uint32 时钟回绕到恰好 0 ms 的发布同样按空快照处理。
- 协议 §8 待 Architect 签字。固件大小以当前嵌入页面为准，网页交付后会随页面包大小变化。

## 审查修正（主代理）

- `task.link` 栈只有 3,584 B，此前实测余量不足 512 B。原实现把 `SatTable` 快照（约 512 B）复制到 kLink 栈上，遥测 lambda 栈帧 560 B。
- 改为把快照放进 `WebModule::Runtime::teleSats`，在 BootArena `web.rt` 里，并用 placement new 以 prvalue 初始化。C++17 保证复制消除。`std::construct_at` 仍会在栈上物化临时量，实测 656 B。
- 重测 `-fstack-usage`：`pollTelemetryPush` 224 B，最坏路径 224 + 1,184 B。现有 `pollStatusPush` 路径是 288 + 1,328 B，遥测峰值低于它。
- 复跑：`tools/main_host_check` 普通与 ASan 均 236/236 通过。`idf.py -B builds/WV2-P5 build` 通过，`rtk_main.bin` 为 1,736,256 B，剩余 12%。

FINISHED
