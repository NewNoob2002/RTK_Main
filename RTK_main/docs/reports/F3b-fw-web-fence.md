# F3b-fw 网页围栏固件交付

基线为 `a16dd6a`，分支为 `feat/f3b-fw`。目标为 ESP32 Xtensa，使用 `IDF_PATH=~/esp/esp-idf`（ESP-IDF v6.1）及 `~/.espressif/python_env/idf6.1_py3.13_env`。

## 实现

| 范围 | 变更 |
| --- | --- |
| `components/web_proto` | `Request::args` 借用原帧内的一层标量对象，校验键名、重复键与嵌套，保留原有顶层字段规则。新增 `not_found`、`dup_name` 和定长 JSON 写入器的结构化数组支持。 |
| `main/modules/web` | 在 `hello.caps` 和 `caps` 发布围栏能力，首次及字段变化时发布 `status.fence`。实现 §10 的八条命令，围栏索引每页五槽、坐标每页最多 16 点，日志和档案各用一帧。若设备信息与完整 GNSS 能力合计超过一帧，先发带围栏能力的 `hello`，再于首个 `config` 前补发完整 `caps`。 |
| `main/modules/fence` | 浏览器校时使用同一时间基，GNSS 和服务器优先。Web 写入复用 `FenceModule::submit()`，在 kLink 同步消费队列，经过电源写入许可与 `StoreWriteGate`。成功写入刷新 `dirty_` 和 MQTT 快照，槽位编辑和删除发 `fence.changed`，离线时复用现有合并机制。 |
| `test/web_proto`、`tools/main_host_check` | 覆盖解析、转义和错误映射。通过真实 Web 请求路径验证八条命令、能力同步、状态差分、两页索引、40 点分成 16/16/8、空槽与重名、写入门控、NVS 失败、MQTT 通知、16 条日志、校时优先级、档案同一定位下刷新报警和 1,024 B 帧边界。 |

## 签字契约边界

- **固定五槽页的反例。** 现有 `FenceStore` 接受 16 个非 NUL 控制字节组成的名称。测试通过 BT 来源写入五个合法的 40 点槽，名称分别重复 U+0001 至 U+0005。每个名称的 16 字节展开为 96 字节 JSON 转义，使用 ID 65535 的完整请求应答合计 1,045 B，即使槽版本和整套版本均为个位数也会超过上限。测试覆盖精确 1,024 B 的成功页和 1,045 B 页的 `failed` 应答。固件保留帧长上限和名称原值。完整读取这类历史数据需要 Architect 裁决分页或名称契约。
- **报警档案的 MQTT 对账。** 冻结 S0 将 `fence.changed` 定义为槽位或整套变更，档案独立通过 `profile_rev` 对账。网页设置档案即刷新该 MQTT 快照，兼容遥测和 `dev.status` 使用新修订版。若任务要求档案写入也发 `fence.changed`，需同步扩展 S0 的事件及服务器去重语义。
- 围栏列表复用存储的来源字段。旧存储格式重启后用 `boot` 表示仅保留版本的删除墓碑。本次沿用既有持久化格式。

## ESP32 资源

同一工具链在修改前构建 `a16dd6a`，以 `idf.py size` 对比。数值单位为字节。

| 项目 | 基线 | F3b-fw | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,176,416 | 1,182,632 | +6,216 |
| Flash Data | 307,360 | 307,984 | +624 |
| IRAM | 115,399 | 115,399 | 0 |
| 静态 DRAM | 100,305 | 100,305 | 0 |
| 镜像总量 | 1,654,360 | 1,661,200 | +6,840 |
| `rtk_main.bin` | 1,654,480 | 1,661,312 | +6,832 |

最小应用分区剩余 304,768 B（16%）。网页运行态增加请求视图和短状态快照，复用现有收发帧缓冲。Xtensa `-fstack-usage` 测得 `handleFenceCmd` 240 B、`fenceLog` 1,360 B、`listFences` 1,168 B、`writePoints` 1,152 B、`patchFence` 304 B，均为单函数静态栈帧。

## 门禁

| 检查 | 结果 |
| --- | --- |
| `clang-format --style=file --dry-run --Werror` | PASS，改动的 C/C++ 文件全部通过。 |
| `python3 -I tools/doc_check/doc_check.py --base a16dd6a` | PASS，54 个改动函数，0 项不合格。 |
| `sha256sum -c docs/frozen.sha256` | PASS，168/168。 |
| `test/web_proto` CMake、构建及 CTest | PASS，常规 4/4，ASan/UBSan 4/4。 |
| `tools/main_host_check` CMake、构建及 CTest | PASS，常规 242/242，ASan/UBSan 242/242。 |
| `idf.py -B builds/f3b-fw build` 与 `idf.py -B builds/f3b-fw size` | PASS，0 条 `warning:` 编译诊断。首次 CMake 配置出现与基线相同的 SDK 配置提示。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/f3b-fw` | PASS，自有对象未引入堆分配符号或静态初始化 guard。 |
| `builds/f3b-fw-trace-off` 独立配置的 build、size、G7b | PASS，`CONFIG_RTK_TRACE_ENABLE=n`，0 条 `warning:` 编译诊断。 |
| `git diff --check` 与前端范围校验 | PASS，`main/web/`、`tools/web_mock/` 无差异。 |
| 真机 Wi-Fi、蜂窝 MQTT、任务栈高水位 | NOT_RUN，任务范围为主机与目标构建验证。 |

ASan/UBSan 沿用工程的 `-fno-sanitize=vptr` 和 `-fno-omit-frame-pointer` 配置。构建、门禁和栈帧日志位于 `builds/f3b-fw-logs/`。
