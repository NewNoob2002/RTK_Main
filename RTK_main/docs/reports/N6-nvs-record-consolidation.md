# N6：同一服务的 NVS 配置合并为单条记录 实现报告

- 分支：`hil/n6`（基于 `main` `1485f28`，任务卡提交 `8fd4aa7`）
- 目标芯片与工具链：ESP32，ESP-IDF v6.1，GCC 15.2（主机测试 GCC 16.2.1）
- 测试日志目录：`builds/n6-logs/`（未纳入版本控制）
- **升级约束**：测试阶段不做旧键/旧格式兼容读取；**升级前需擦除配置分区（工厂配置除外）**。记录长度或任一字段校验不符时按无效处理并回到默认值。

## 1. 新记录布局与大小

所有合并记录均采用固定布局结构体 + `static_assert(sizeof)`，仅含字节对齐成员（无 C++ 填充字节落盘），每次用户设置操作仅调用一次 `store::writeBlob`；写失败时返回 `fw::Result::kIoError`，不更新运行态快照与 `configRev`，NVS 保持旧记录。

| 服务 / 分组 | NVS 命名空间 / 键 | 结构体与大小 | 字段布局（偏移 / 长度）与校验 | 删除的旧键 / 兼容路径 |
| --- | --- | --- | --- | --- |
| GNSS 基站 `gnss.base` | `gnss/base_v1` | `BaseRecord`（`static_assert(sizeof == 44U)`） | `mode` (0, 1B, `0..1`), `baseType` (1, 1B, `0..1`), `svyS` (2, 2B LE, `5..3600`), `svyAccCm` (4, 2B LE, `10..1000`), `svyToS` (6, 2B LE, `svyS+10..3600`), `fixLat` (8, 8B LE, `±90e9`), `fixLon` (16, 8B LE, `±180e9`), `fixHeight` (24, 4B LE, `-1e6..1e8`), `rtcmOut` (28, 14B v1 blob), `msm` (42, 1B, `4\|7`), `rtcmOverride` (43, 1B, `0..1`) | 删除原 10 个独立键（`mode`/`base_type`/`svy_s`/`svy_acc_cm`/`svy_to_s`/`fix_lat`/`fix_lon`/`fix_h_mm`/`rtcm_out`/`msm`）的 NVS 读写绑定 |
| GNSS 用户配置 `gnss.config` | `gnss/cfg_v1` | `ConfigRecord`（`static_assert(sizeof == 111U)`） | `rate` (0, 1B, `1/2/5/10/20`), `gsv` (1, 1B, `0..1`), `out` (2, 106B v2 编码区), `ggaGate` (108, 1B, `0..1`), `ggaMinSats` (109, 1B, `0..40`), `outLen` (110, 1B, `<=106` 且 `GnssOutConfig::decode` 含长度/CRC 通过) | 删除 `rate`/`gsv`/`out`/`gga_gate`/`gga_min_sats` 散键读写、旧 `out` v1 迁移与 GGA 门控延迟去抖落盘；控制台与 Web 门控统一立即单次提交 |
| 4G 拨号 | `net/apn_v3` | `ApnRecord`（`static_assert(sizeof == 99U)`） | `apn` (0, 32B NUL 结尾), `user` (32, 32B NUL 结尾), `pass` (64, 32B NUL 结尾), `auth` (96, 1B, `0..3` 或 `0xFF`), `enable` (97, 1B, `0..1`), `configured` (98, 1B, `0..1`) | 删除 `net/en`、`net/apn_v2`、`net/apn_v1` 与 `apn`/`usr`/`pwd` 三个散键的定义和读取后备 |
| NTRIP | `rtk/ntrip_v1` | `NtripRecord`（`static_assert(sizeof == 135U)`） | `host` (0, 64B NUL 结尾), `mount` (64, 32B NUL 结尾), `user` (96, 17B NUL 结尾), `pass` (113, 17B NUL 结尾), `portLo` (130, 1B), `portHi` (131, 1B, 端口非 0), `enable` (132, 1B, `0..1`), `interval` (133, 1B, `0..60`), `source` (134, 1B, `0..2`) | 删除 `store::kPhoneNtripKey`（`rtk/ntrip_cfg`）与启动迁移分支；已核实手机 0x12 读写经 `BtLinkModule` → `settings::Service` → `StorageModule` 统一操作 `ntrip_v1`，不再依赖 `kPhoneNtripKey` |

- `nvs_store_erase_user`（`components/nvs_store/NvsStore.c:481`）核对：覆盖 `"gnss"`、`"rtk"`、`"link"`、`"dbg"`、`"boot"`、`"net"`、`"ntrip"`、`"fence"`，与上述所有新记录命名空间完全一致，无需改动。

## 2. 关键设计取舍与行为变化

### 2.1 `gnss/baud` 保留独立单键的理由

1. **启动阶段解耦**：`BootConfig.cpp` 在 `stepEarlyConfig`（`GnssModule` 初始化前）直接读取 `gnss/baud` 作为主机 UART 初始目标波特率与启动期配置计数，不需要解码 111 B 的 `GnssOutConfig` 记录。
2. **探测/切速路径独立**：`GnssModuleMaintenance.cpp` 的 `persistBaudAndSave` 与 `cache_baud` 协同工作，仅更新 4 字节用户波特率覆盖；`gnss freset` 通过 `nvs_erase_all("gnss")` 一次性清除 `cfg_v1`、`base_v1`、`baud` 及探测缓存。
3. **无撕裂风险**：`gnss/baud` 为单条 4 字节标量，不存在多键半写问题，保留单键可避免与 `cfg_v1` 产生跨阶段/跨路径写竞争。

### 2.2 控制台 `config` 命令兼容方案

- **`config show`（`config` / `config gnss`）与启动明细**：未改动冻结头 `fw/StoreKey.hpp`，仅在 `main/modules/storage/StoreCatalog.hpp` 中为 `StoreGroup` 增加 4 个可选记录元数据字段（`record`、`validRecord`、`recordFields`、`fieldSize`），并在 `StoreKeys.hpp/.cpp` 新增 `store::StoreGroupReader`。
- `StoreGroupReader` 一次读取并校验分组记录（如 `gnss/cfg_v1`、`gnss/base_v1`），按各字段在 `StoreKey::maxSize` 下的偏移切片解码，复用原有 `formatKeyLine` 与 `gnssBaseValueName`（输出 `1 (base)`、`1 (fixed)` 等枚举名）；`gnss.config` 前 5 项取自 `cfg_v1`（`out` 通过 `gnssConfigFieldSize` 读取 `outLen` 显示原有 `blob(NB)`），末项 `baud` 回落 `formatKey` 读独立单键；并在 `StoreCatalog.cpp` 用 `static_assert(offsetof(...))` 锁定结构体偏移与目录键表一致。
- **`config set` / `config get` 与对外协议**：字段名保持不变；`config set` 经既有 `settings::Service` → `SettingsBackend` 投递至 `GnssModule`/`StorageModule`，内部对整条记录执行读-改-写并单次 `writeBlob`。Web（`settings.ts`、`pages/output.ts`）、蓝牙 0x09/0x12、MQTT 协议与字段名均未改变。

### 2.3 4G 持久化与拨号待就绪行为变化

- **原实现**：接到 4G 启用或 0x09 SET 请求时，先落盘 APN（`net/apn_v2`），等蜂窝 PDP 首次 Ready 后再异步写 `net/en`；若在 PDP Ready 前重启，重启后开关回到关闭。
- **N6 实现**：为保证一次操作仅做一次 `writeBlob` 且 APN 与开关严格一致，设置成功时通过 `StorageModule::commitApn` 将 `enable`、`configured` 与 APN/用户/密码/认证方式一并写入 `net/apn_v3`；运行期仍保留 `NetConfigView::enableToken` 标识 PDP 待就绪状态（修改 APN 刷新令牌，Ready 后 `pollNetEnable` 仅清零运行期令牌，不再写 NVS）。
- **行为变化**：**拨号就绪前重启会恢复已提交的开关**（重启后 `BootConfig::netEnable == true`、`NetConfigView::enable == true`）。该变化已同步到 `docs/protocol/phone_protocol.md` N2c 节并列入下方 HIL 场景。

## 3. 冻结文件变更清单

`docs/frozen.sha256` **未改动**（按规则由 Architect 验收后重算）。本次按任务卡“文档同步”要求修改了以下 2 份冻结清单内的文档文件，其余 166/168 项哈希全部匹配：

1. `RTK_main/docs/adr/ADR-0014-runtime-config.md`：在 §2.5、§2.6 补充 N6 存储修订（`gnss/cfg_v1` 111 B、`gnss/base_v1` 44 B、`gnss/baud` 保留单键、升级前需擦除配置分区说明）。
2. `RTK_main/docs/protocol/phone_protocol.md`：同步 §4 0x0D 注释（`gnss/cfg_v1`）、§6 0x12 持久化键说明（`rtk/ntrip_v1`，移除 `rtk/ntrip_cfg` 迁移）以及 N2c 0x09 SET 单次写入 `net/apn_v3` 与“拨号就绪前重启会恢复已提交开关”的行为说明。

## 4. 改动文件

- GNSS 存储与模块：`main/modules/gnss/GnssKeys.hpp`、`GnssModule.hpp`、`GnssModule.cpp`、`GnssModuleCmds.cpp`、`GnssModuleMaintenance.cpp`、`GnssModuleMode.cpp`、`GnssModuleProbe.cpp`、`GnssModuleStore.cpp`
- 4G 与 NTRIP 存储：`main/def/NetDef.hpp`、`main/modules/net/NetStore.hpp`、`NetStore.cpp`、`main/modules/storage/StorageModule.hpp`、`StorageModule.cpp`
- 控制台目录与读显：`main/modules/storage/ConfigCmds.cpp`、`StoreCatalog.hpp`、`StoreCatalog.cpp`、`StoreKeys.hpp`、`StoreKeys.cpp`
- 主机测试与替身：`tools/main_host_check/CMakeLists.txt`、`GnssResetCheck.cpp`、`GnssStreamCheck.cpp`、`MainHostCheck.cpp`、`shim/nvs.h`、`shim/NvsShim.c`
- 文档与报告：`docs/adr/ADR-0010-gnss.md`、`docs/adr/ADR-0014-runtime-config.md`（冻结）、`docs/protocol/phone_protocol.md`（冻结）、`docs/reports/N6-nvs-record-consolidation.md`

## 5. 验证结果

| 检查项 | 状态 | 实际命令与结果摘要 |
| --- | --- | --- |
| 主机常规测试（15 套） | **PASS** | `cmake -S <dir> -B builds/n6-<name> -G Ninja && cmake --build ... && ctest --output-on-failure`：15/15 套、385/385 全部通过（含 `tools/main_host_check` 246/246、`tools/t13_host_check` 48/48、`test/gnss` 9/9 + 全驱动 10/10、`test/nvs_store` 29/29、`test/cellular` 6/6、`test/settings` 2/2 等）。覆盖 `base_v1`/`cfg_v1`/`apn_v3`/`ntrip_v1` 往返、默认值、长度不符、字段越界、写失败不发布快照、单次 `writeBlob` 计数、旧键忽略、`StoreGroupReader` 黄金对比及 4G 拨号就绪前重启恢复。 |
| 主机 ASan/UBSan（15 套） | **PASS** | `-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g`（含 LeakSanitizer 泄漏检测）：15/15 套、385/385 全部通过（含 `tools/main_host_check` 246/246、`tools/t13_host_check` 48/48、`test/gnss` 全驱动 10/10）。 |
| Web 类型检查与测试 | **PASS** | `main/web/app` 下执行 `npm run typecheck && npm test`（离线复用 `builds/n6-web/node_modules`，测后移除临时符号链接）：`tsc --noEmit` 与 `tsconfig.test.json` 零错；Vite 构建 + zopfli 打包通过（`67802 B / 73728 B`）；Vitest `Test Files 19 passed (19)`、`Tests 179 passed (179)`。 |
| ESP-IDF 主构建（默认） | **PASS** | `idf.py -B builds/n6-idf -DSDKCONFIG="$PWD/builds/n6-idf/sdkconfig" build`：构建成功，`warning:` 计数为 0（严格告警开启）。 |
| ESP-IDF 构建（Trace 关闭） | **PASS** | `idf.py -B builds/n6-trace-off ... -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;builds/n6-trace-off/trace_off.defaults" build`：构建成功，`warning:` 计数为 0。 |
| G7b 堆与异常/RTTI 门禁 | **PASS** | `python3 -I tools/g7b_check/g7b_check.py --build builds/n6-idf`：自有目标文件 180 个，放行 0 个堆符号，0 个未定义 `__cxa_guard`，6/6 白名单符号，`G7b PASS`。 |
| 格式检查 | **PASS** | `clang-format --style=file --dry-run --Werror <23 个改动 C/C++ 文件>`：退出码 0，零格式违规。 |
| 函数注释门禁 | **PASS** | `python3 -I tools/doc_check/doc_check.py --base 8fd4aa7`：`改动函数 43 个，不合格 0 个`。 |
| 冻结哈希校验 | **PASS（2 份授权文档已列）** | `sha256sum -c --quiet docs/frozen.sha256`：166/168 通过；仅任务卡要求同步的 `docs/adr/ADR-0014-runtime-config.md` 与 `docs/protocol/phone_protocol.md` 变更，`docs/frozen.sha256` 未修改。 |
| HIL / 烧录 / 串口 / VPS | **NOT_RUN** | 按约束未执行，详见第 7 节。 |

## 6. RAM / Flash 变化

基线数据取自 `builds/n6-logs/baseline.log`（同一 ESP-IDF v6.1 与默认 ESP32 配置，基线 `8fd4aa7`），对比本次 `builds/n6-idf` 的 `idf.py size`：

| 指标 | 基线（`8fd4aa7`） | N6（`builds/n6-idf`） | 变化 |
| --- | ---: | ---: | ---: |
| Flash Code（`.text`） | 1,190,904 B | 1,188,368 B | **-2,536 B** |
| Flash Data（`.rodata` + `.appdesc` + `.tdata`） | 317,856 B | 317,056 B | **-800 B** |
| IRAM | 115,399 B | 115,399 B | 0 B |
| DRAM 总计（`.data` + `.bss`） | 100,601 B | 100,585 B | **-16 B** |
| 其中 DRAM `.data` | 55,305 B | 55,289 B | -16 B |
| 其中 DRAM `.bss` | 45,296 B | 45,296 B | 0 B |
| RTC SLOW | 68 B | 68 B | 0 B |
| Total image size（`idf.py size`） | 1,679,504 B | 1,676,152 B | **-3,352 B** |
| 应用二进制 `rtk_main.bin` | 1,679,616 B (`0x19a100`) | 1,676,272 B (`0x1993f0`) | **-3,344 B** |

合并记录后移除了多键描述/回调表、旧格式迁移与 GGA 门控去抖重试状态机，Flash 减少 3,344 B、静态 DRAM 减少 16 B；最小 app 分区剩余 `0x46c10` B（约 290 KB，15%）。

## 7. HIL 待测场景（全部 NOT_RUN）

1. **[NOT_RUN] 升级前擦除与默认启动**：擦除配置分区中除工厂配置外的全部配置，保留 `fac/sn` 等出厂数据；上电核对 `config gnss` 显示 `default`，`gnss.base` 默认 `rover / survey 20s / 150cm / 120s / MSM4`，`gnss.config` 默认 `1 Hz / GSV on / GGA gate off (8)`，4G 默认关闭，NTRIP 默认关闭。
2. **[NOT_RUN] GNSS 基站固定坐标 / 自测模式持久化**：设置固定坐标基站（`gnss base fixed ...` + `gnss mode base` + `gnss out rtcm msm 7`）与自测基站（`gnss base survey ...`），核对 `config gnss` 逐字段与枚举名显示正确；物理断电重启后核对全部基站参数完整保持。
3. **[NOT_RUN] GNSS 用户配置持久化**：通过控制台 `config set` / `gnss rate` / `gnss out` / Web 页面修改定位频率、GSV、输出表与 GGA 质量门控（开关及最低卫星数），验证 `config gnss` 与 Web 读回一致；物理断电重启后核对保持；执行 `gnss freset` 后核对恢复默认。
4. **[NOT_RUN] 4G 开关与 APN 持久化及拨号就绪前重启**：通过 Web 与 App 0x09 设置 APN、用户名、密码、认证方式并开启 4G，核对断电重启后配置与开关保持；另测无卡/无信号或 PDP Ready 前断电重启，验证**重启后恢复已提交的 4G 开关**（N6 行为变化）并继续尝试拨号；关闭 4G 后重启保持关闭。
5. **[NOT_RUN] NTRIP 配置持久化与 0x12 读写**：通过 Web 与 App 0x12 读写主机、端口、挂载点、账号密码、开关、GGA 间隔及 `rtcm.source`，断电重启后核对全部字段保持且收流正常。
6. **[NOT_RUN] Web 与 App 回归**：确认 Web 页面（输出配置、GNSS 设置、4G、NTRIP）与手机 App 0x09/0x12 读写字段与原有版本完全一致。

## 8. 终审修复（响应 DeepSeek 初审与终审意见）

DeepSeek 只读初审报告见 [N6-deepseek-review.md](N6-deepseek-review.md)（结论：**Approve**，无 High 级缺陷，提出 3 项 Low、4 项 Nit 与若干测试缺口）。按终审意见逐条处理如下：

1. **L1（Low，死状态与冲刷命令）**：保持 GGA 门控同步整条写入（符合“一次操作一次 `writeBlob`”），删除 `AppData.hpp` 中 `GgaGatePersist` / `ggaGatePersist`、`GnssModuleCmds.cpp` 中 `kFlushGgaGate` 分支以及 `WebModule.hpp/.cpp` 中死守卫（`RequestKind::kExit`、`kExitFlushTimeoutMs`、`requestOledExit` / `handleExitReq` 中的 `ggaGatePersist` 检查）与对应测试。`GnssSubDef.hpp` 中保留枚举号 `18` 为保留位注释（不重编号），并新增对称的 `kGnssSaveFenceVerb = 253U`（与 `StorageModule::kSaveFence` 对称）供 `PowerModule::pollSaveFence(false)` 维持关机 `kSave` 阶段 `kIo` 队列队尾栅栏。
2. **L2（Low，NTRIP 写前校验不对称）**：在 `StorageModule.cpp` 抽出 `validNtripRecord(const NtripRecord &)` 供 `saveNtrip()` 与 `loadNtripConfig()` 共用；写前非法直接返回 `ESP_ERR_INVALID_ARG`，经 `setNtripGroupCmd` 映射为 `fw::Result::kInvalidArg`（不触发写盘、不改快照）。
3. **L3（Low，`commitApn` 错误码映射）**：在 `StoreKeys.hpp/.cpp` 导出 `store::mapStoreError(esp_err_t)`，`StorageModule::commitApn` 与 `setNtripGroupCmd` 均使用该函数，使 `ESP_ERR_INVALID_ARG` 正确返回 `fw::Result::kInvalidArg` 而非 `kIoError`。
4. **N1（Nit，`StoreGroupReader::format` 标量解码保护）**：在 `StoreKeys.cpp` 中对 `fw::StoreType::kBlob` 显式跳过标量解码循环并增加 `width <= field.size()` 边界检查。
5. **N2（Nit，`base_rtcm_override_` 读取加锁）**：在 `GnssModuleMode.cpp` 的 `cmdSetBase` 与 `catalogBaseConfig` 中与 `writeBaseConfig` 对称地持有 `OptionalMuxGuard` 原子读取 `base_cfg_` 和 `base_rtcm_override_`，并补充唯一运行期写者（`kIo`）注释。
6. **N3（Nit，被拒记录 `config show` 显示区分）**：调整 `StoreGroupReader` 构造函数，记录缺失（`ESP_ERR_NVS_NOT_FOUND`）仍显示 `default`，记录存在但长度不符或校验失败时置为错误并在 `config show` 显示 `error`，与启动日志告警语义一致。
7. **N4（0x12 主机截断）**：属 `docs/protocol/phone_protocol.md` 既有协议约定，未改动代码。
8. **冻结文件说明补充**：`docs/frozen.sha256` 保持未改，待合入前统一重算。按 `AGENTS.md` `docs/**` 冻结范围口径，本次共修改 3 份冻结文档——`docs/adr/ADR-0014-runtime-config.md`、`docs/protocol/phone_protocol.md`（均在 `docs/frozen.sha256` 清单内）以及 `docs/adr/ADR-0010-gnss.md`（属 `docs/**` 范围、当前未列入 `docs/frozen.sha256`）。

### 终审补充测试与复验结果

- **补充主机测试**：
  - `GnssStreamCheck.cpp` 链接真实 `ConfigCmds.cpp` / `StoreCatalog.cpp`，直接执行 `config gnss` 控制台命令并逐行比对完整文本输出（涵盖有效 `cfg_v1` + `base_v1` 含 `1 (base)`/`1 (fixed)` 枚举名与 `baud`，以及损坏 `cfg_v1` 显示 `error`）。
  - `GnssResetCheck.cpp` 验证损坏与截断 `base_v1` 显示 `error`、缺失显示 `default`、`kGnssSaveFenceVerb` 栅栏行为，以及 T5 CM680 降速回写 `cfg_v1` 时保留已加载的自定义 `out` 覆盖表。
  - `MainHostCheck.cpp` 补充 `commitApn` 与 `saveNtrip` 写前参数非法返回 `kInvalidArg`（0 次 `writeBlob`、快照不变）断言，并将 `powerNoReopen` 切换为校验 `kGnssSaveFenceVerb`。
- **全量复验**：
  - 主机常规 + ASan/UBSan：**PASS**，15/15 套（385/385 常规 + 385/385 ASan/UBSan 含 LSan）。
  - Web：`npm run typecheck && npm test` **PASS**（Vite + zopfli `67802 B / 73728 B`，Vitest `19 passed (19)`、`179 passed (179)`）。
  - ESP-IDF 构建（默认 + `CONFIG_RTK_TRACE_ENABLE=n`）与 G7b：**PASS**，0 告警，`G7b PASS`（0 堆符号）。终审清理死代码后 `rtk_main.bin` 进一步降至 `1,676,240 B`（`0x1993d0`，较基线 **-3,376 B**），Flash Code `1,188,344 B`（**-2,560 B**），Flash Data `317,056 B`（**-800 B**），DRAM `100,585 B`（**-16 B**），IRAM `115,399 B`（`0 B`）。
  - 静态与冻结检查：`clang-format` **PASS**、`doc_check --base 8fd4aa7` **PASS**（`改动函数 51 个，不合格 0 个`）、`sha256sum -c docs/frozen.sha256` 仅 `ADR-0014` 与 `phone_protocol.md` 变更（166/168 OK，`docs/frozen.sha256` 未改）。
  - HIL / 烧录 / 串口 / VPS：**NOT_RUN**。

FINISHED
