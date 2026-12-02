# WP-FENCE F1b 实现与验证

实现基线为 `feat/wp-fence` 的 `fcde9d7`。任务书为 [WP-FENCE-F1b](../tasks/WP-FENCE-F1b.md)。

## 改动

- `main/modules/fence/FenceModule.*` 在 kLink 上维护单个 340 B 定点草稿，处理开始、加点和结束。结束、按名修改、删除和导入共用围栏写队列、`WriteGuard` 与 LinkService 延迟应答。断连取消未执行的写入并释放解析器载荷，草稿留在 RAM 供重连后续打或按名重试。重新开始、成功提交和设备重启会结束原草稿的有效期。
- `main/modules/fence/FenceStore.*` 在队列执行时解析 `kNoSlot` 修改和删除的目标名称。修改保留点、名称和设备内部档案类型。同名导入与手工提交沿用整槽替换。读取与 CRC 解码顺序执行，缩短 NVS 读调用链。
- `main/modules/fence/FenceWire.*` 校验 0x62 操作码和设置字段，仅对 Nav 0x61 SET 执行整记录的坐标归一化。`FenceGeo.*` 提供共用的小端 binary64 坐标读取。
- `tools/main_host_check/FenceCheck.cpp` 通过真实 LinkService 验证 0x61 度分导入和回读、0x62 设置及停用后删除、手工草稿的容量和定位边界、断开取消、NVS 失败重试以及 40 点暂存区重叠搬移。纯转换用例覆盖十进制度原样、全度分、混合触发、南纬西经、非有限值、分为 60、经纬度边界和不足 1 度。`shim/NvsShim.c` 的 blob 容量扩至 676 B，以便逐点校验完整的持久化记录。

待写请求轮到队首后才占用 `workspace_`。对 40 点记录，工作区前缀与尾部 `scratch()` 重叠。`FenceStore::apply` 先完整校验源记录，再用 `memmove` 搬移，随后填写 NVS 封装和 CRC。普通 `Reply` 继续使用原有容量。

## Nav 协议补充

`AGENTS.md` 冻结 `docs/protocol/`，本节补充 [手机协议的 WP-FENCE F1 小节](../protocol/phone_protocol.md#wp-fence-f1-nav-本地围栏)。

0x62 SET 载荷为 48 B。字节 0–15 是定宽补零的 UTF-8 名称，16 是 Enable，17 是 Set_Code，18 是 Warn_type（1 区域内，2 区域外），19–21 依次是 LED、蜂鸣和振动。22–31 保留，32–47 的两个坐标字段忽略。Enable 和三个开关只接受 0 或 1。应答为 `01 01`（成功）或 `02 02`（失败）。

| Set_Code | 设备行为 |
| --- | --- |
| 1 开始 | 校验名称和设置。名称已存在或有空槽时重置草稿并立即应答。 |
| 2 加点 | 从当前 GNSS 快照取点，定位须有效且年龄 ≤ 2,000 ms。点量化为 `int32` 的 1e-7 度。与末点相同时成功且不增加点数。无草稿、定位无效或过期、已满 40 点或固件关闭 GNSS 时失败。立即应答。 |
| 3 结束 | 名称须与草稿一致且已有至少 3 点。把十进制度记录提交到写队列，成功后清草稿，失败后保留。 |
| 4 修改 | 按名更新启用状态、报警类型和三路开关，持久化后应答。输出掩码为 `p19 \| (p21 << 1) \| (p20 << 2)`。 |
| 5 删除 | 按名删除，兼容 F1 接受的 18 B 及更长载荷。Nav App 删除时先发送码 4（Enable=0），收到成功后发送码 5。 |
| 0 或其他值 | 返回失败。 |

码 4 样例为 `A` 区停用、区域外报警、仅蜂鸣开启。载荷以 `41` 和 15 个 `00` 开头，随后为 `00 04 02 00 01 00` 和 26 个 `00`。请求的 sender=0、type=2，CRC 小端为 `FC 39 CD C5`。主机测试按协议 §1 独立构造帧头并用固定字节逐字节比较完整的 72 B 帧，CRC 由 zlib 复核。

0x61 导入按旧格式裁掉点数之外的附加字节。如果任一点 `|lat| > 90` 或 `|lon| > 180`，整条记录的纬经坐标均按度分解释。设 `d = floor(abs(v)/100)`，`m = abs(v) - 100*d`，结果为保留原符号的 `d + m/60`。非有限值、`m >= 60` 或转换后越出 WGS84 范围会拒绝导入。所有值都在十进制度范围内时原样采用，因而全部在范围内的度分输入按十进制度解释。0x61 查询应答输出十进制度，沿用 F1 的闭合点格式。

## 资源数据

`idf.py size` 对比使用同一份 `sdkconfig`、ESP-IDF v6.1、Xtensa GCC 15.2.0 和 `-fstack-usage`。基线使用现有的 `builds/WP-FENCE`，候选使用 `builds/F1b`。数值均为字节。

| 项目 | F1 基线 | F1b | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,160,000 | 1,161,860 | +1,860 |
| Flash Data | 310,552 | 310,568 | +16 |
| OTA 镜像 `.bin` | 1,642,336 | 1,644,592 | +2,256 |
| IRAM | 115,399 | 115,399 | 0 |
| DRAM `.data` | 56,233 | 56,601 | +368 |
| DRAM `.bss` | 45,192 | 45,192 | 0 |
| 静态 DRAM 合计 | 101,425 | 101,793 | +368 |

OTA 槽剩余 321,488 B。按任务书的蓝牙模式实测低水位 41,844 B 扣除 368 B 静态增量，估算为 **41,476 B**，距 40,960 B 门槛约 516 B。此值只估算静态变化，F1b 的运行时低水位待实测。

### Xtensa 栈

数据取自 `builds/F1b/esp-idf/main/CMakeFiles/__idf_main.dir/modules/fence/*.cpp.su` 与 `link_core` 和 `nvs_flash` 的 `.su` 文件。基线围栏与 LinkService 的 `.su` 摘录在 `builds/F1b-logs/`。下表为单函数静态栈帧，单位为字节。

| 函数 | F1 基线 | F1b |
| --- | ---: | ---: |
| `LinkService::pollDeferred` / 完成回调 | 64 / 32 | 64 / 32 |
| `FenceModule::finishNavWrite` | 128 | 96 |
| 写入提交 / `access` / `drain` / 队列回调 | 48 / 64 / 32 / 96 | 48 / 64 / 32 / 96 |
| `FenceModule::nav` / `deferNavWrite` / 取消回调 | 80 / 内联在 `nav` / 32 | 80 / 32 / 32 |
| `FenceModule::prepareNavWrite` / `encodeNavDraft` / `appendNavPoint` | — | 48 / 64 / 192 |
| `FenceStore::apply` / `findFree` | 256 / — | 256 / 32 |
| `FenceStore::get` / 槽读取或解码辅助函数 | 112 / 80 | 64 / 80 |
| `navSetCode` / `navOutputs` / `normalizeNavCoordinates` / `readCoordinate` | — | 48 / 48 / 80 / 32 |

从 `pollDeferred` 累加到 `FenceStore::apply`，F1 为 720 B，F1b 为 688 B。F1b 的码 4 在 `get` 中读取 NVS，IO 返回后才调用 `decodeSlot`。从 `pollDeferred` 累计到 `nvs::NVSPartition::read`，F1 替换已有 blob 时经 `cmpMultiPageBlob` 查找页的路径为 1,408 B，F1b 码 4 经 `readMultiPageBlob` 查找页的路径为 1,392 B。共用写入链的围栏侧减少 32 B。加点路径的 `nav`、`appendNavPoint` 和定位槽 `read` 合计 320 B，定位判定的 `update` 仍为 224 B。kLink 配置栈为 3,584 B。静态累加未计入调度、中断或寄存器窗口溢出的运行时开销，实际 HWM 待测。

## 验证

| 命令或项目 | 结果 |
| --- | --- |
| `tools/ci/run_gates.sh --skip-idf --base fcde9d7 --prefix F1b-gates` | **PASS**，33 项。主机普通和 ASan/UBSan 套件、GNSS 全驱动、冻结摘要、clang-format 和 Doxygen 均通过。G6 检查 20 个函数，0 个不合格。日志见 `builds/F1b-gates-logs/`。 |
| `ctest --test-dir builds/F1b-gates-main_host_check --output-on-failure` | **PASS**，240/240。 |
| `ctest --test-dir builds/F1b-gates-main_host_check-asan --output-on-failure` | **PASS**，240/240。沙箱内 LeakSanitizer 因访问测试进程受限而失败。门禁在 `ASAN_OPTIONS=detect_leaks=0` 下保留地址和未定义行为检查，最终 `main_host_check` 又在本机复跑并启用 LeakSanitizer，见 `builds/F1b-logs/main-host-lsan.log`。 |
| `IDF_COMPONENT_MANAGER=0 idf.py -B builds/F1b -DSDKCONFIG=builds/F1b/sdkconfig build` 及 `size` | **PASS**，零编译警告。首次配置带 `-DCMAKE_CXX_FLAGS=-fstack-usage`，后续复用。 |
| 同命令使用 `builds/F1b-nognss` 和其 `sdkconfig` | **PASS**，`CONFIG_RTK_GNSS_ENABLE=n`，镜像 1,495,952 B。 |
| 同命令使用 `builds/F1b-trace-off` 和其 `sdkconfig` | **PASS**，`CONFIG_RTK_TRACE_ENABLE=n`，镜像 1,625,760 B。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/F1b`，与 `builds/WP-FENCE` 比较 | **FAIL（F1 基线遗留）**。两份输出逐字节一致，11 条白名单外异常/RTTI 符号和 1 条拉入链不符。无新增项。 |
| Nav App 2.0.0 真机、蓝牙模式最低堆、kLink 实际栈 HWM | **NOT_RUN**。按任务范围只运行主机和固件构建验证，未连接设备。 |

固件构建、尺寸和 G7b 日志在 `builds/F1b-logs/`。冻结协议文档的 F1b 补充位于本报告。

## Neon 评审 Low 项修复

本轮以 `b39fe0c` 为基线，处理 [Neon 评审](WP-FENCE-F1b-review-neon.md) 的四项 Low。

1. `FenceModule.cpp` 中，0x62 码 2 的 16 字节名称域全零时沿用旧客户端行为。其他载荷采用现有 Nav 名称校验，归一后的名称须等于当前草稿名。校验失败立即返回 `02 02`，草稿保持原样。
2. `FenceCheck.cpp` 经真实 Nav 路由校验码 4 拒绝 `warn_type=0`，并从持久化记录核对合法修改保留原名称、顶点和 `record[22]=3`。
3. `FenceCheck.cpp` 校验 0x61 的 680 B 度分记录经过工作区重叠搬移后，裁掉第 41 个闭合点并逐点回读剩余 40 点。码 5 接受 18 B、拒绝 17 B。草稿用例覆盖断连后继续加点、二次码 1 清空旧点、非法字段或满槽新名称的码 1 失败后保留草稿，以及码 2 名称匹配、全零兼容、不同名称、非法 UTF-8 和首字节为零但字段非全零。
4. `FenceCheck.cpp` 增加纯度分转换的负半轴越界、东西经超限和双侧极点及反子午线精确值断言，并覆盖短头、截断点和声明点数与记录长度不符。

| 命令或项目 | 结果 |
| --- | --- |
| `clang-format --style=file --dry-run --Werror`（两个改动的 C++ 文件）和 `git diff --check` | **PASS**。 |
| `python3 -I tools/doc_check/doc_check.py --base b39fe0c` | **PASS**，检查 1 个生产函数，不合格 0 个。通过临时 PATH 入口直接调用本机缓存的 Lizard 1.26.0。 |
| `sha256sum --quiet -c docs/frozen.sha256` | **PASS**，冻结输入一致。 |
| 修复前构建并运行 `fence_check` | **FAIL（预期复现）**，新增的 0x62 应答断言在旧实现下失败。 |
| `cmake --build builds/F1b-gates-main_host_check` 和同目录 `ctest --output-on-failure` | **PASS**，240/240。 |
| `cmake --build builds/F1b-gates-main_host_check-asan` 和同目录 `ASAN_OPTIONS=detect_leaks=0 ctest --output-on-failure` | **PASS**，240/240，启用 ASan/UBSan。默认开启的 LeakSanitizer 因沙箱 ptrace 限制无法运行。 |
| `IDF_COMPONENT_MANAGER=0 idf.py -B builds/F1b -DSDKCONFIG=builds/F1b/sdkconfig build` 及 `size` | **PASS**，构建零告警。相较本报告原 F1b 数据，Flash Code +92 B、镜像 +80 B（1,644,672 B，OTA 槽余 321,408 B），静态 DRAM 仍为 101,793 B。Xtensa 静态栈帧 `nav` 为 80 B、`appendNavPoint` 为 192 B。 |
| 同一构建命令分别使用 `builds/F1b-trace-off`、`builds/F1b-nognss` 及各自 `sdkconfig` | **PASS**，两份构建均零告警。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/F1b` | **FAIL（基线遗留）**，与修复前 `builds/F1b-logs/g7b.log` 逐字节一致。 |
| Nav App 2.0.0 真机联调、蓝牙模式最低堆、kLink 实际栈 HWM | **NOT_RUN**，本轮验证范围为主机测试与离线构建。 |

日志位于 `builds/F1b-review-fix-logs/`。
