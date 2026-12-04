# N6 单记录合并 —— 只读代码审查（deepseek）

- 审查对象：`git diff 8fd4aa7..HEAD`（分支 `hil/n6`，提交 d5abadb / bd7e47b / d5f639d）
- 任务卡：`docs/tasks/N6-nvs-record-consolidation.md`；实现报告：`docs/reports/N6-nvs-record-consolidation.md`
- 范围：`gnss/cfg_v1`(111 B)、`gnss/base_v1`(44 B)、`net/apn_v3`(99 B)、`rtk/ntrip_v1`(135 B) 四条合并记录
- 方式：只读静态审查（**未**构建、未烧录、未运行 host 测试，故报告中的 PASS 数字未复现），未修改任何源码、未提交

## 结论

**Approve**。四个合并记录的结构布局、长度校验、写入原子性与失败语义均正确；控制台 `config show/set`、Web、蓝牙 0x09/0x0D/0x12 的字段名与行为未变；恢复出厂与 `gnss` 擦除路径覆盖全部新键；并发写入在记录级为“整条覆盖”，不会产生半条记录。
未发现 High 级缺陷。以下 3 条 Low 与 4 条 Nit 建议后续处理，不阻塞合并。

## 记录结构与长度校验（核对通过）

| 记录 | 结构 | 一致性证据 |
| --- | --- | --- |
| `gnss/cfg_v1` 111 B | `rate,gsv,out[106],ggaGate,ggaMinSats,outLen` | `GnssKeys.hpp:231-238` `static_assert(sizeof==111)`；`StoreCatalog.cpp:117-123` 锁定各字段偏移（`ggaGate==2+106`、`ggaMinSats==3+106`）；offset 与 `kConfigKeys` 前 5 项 `maxSize` 累加完全吻合（1+1+106=108、+1=109、+1=110） |
| `gnss/base_v1` 44 B | `mode,baseType,svyS,svyAccCm,svyToS,fixLat,fixLon,fixHeight,rtcmOut[14],msm,rtcmOverride` | `GnssKeys.hpp:219-233`；`StoreCatalog.cpp:124-133` 锁定偏移 0/1/2/4/6/8/16/24/28/42；键表 `maxSize` 与记录宽度逐项相等 |
| `net/apn_v3` 99 B | `apn[32],user[32],pass[32],auth,enable,configured` | `NetStore.hpp` `static_assert(sizeof(ApnRecord)==99)`；`NetStore.cpp:validApn` 要求每字段 `back()=='\0'`、`validText`、`auth<=3 || auth==kAutoApnAuth` |
| `rtk/ntrip_v1` 135 B | `host[64],mount[32],user[17],pass[17],portLo,portHi,enable,interval,source` | `StorageModule.cpp:807-825` `static_assert(sizeof(NtripRecord)==135)`；`loadNtripConfig` 校验 `enable<=1`、`interval<=kNtripMaxGgaSeconds`、`source<=2`、`port!=0`、全部字段 NUL 结尾 |

- 读取长度校验：记录键一律 `readBlob` + `used == sizeof(record)`/`bytes.size() != sizeof(record)` 拒绝（`GnssModuleStore.cpp:145-149`、`GnssModuleMode.cpp:59-61`、`NetStore.cpp:load`、`StorageModule.cpp:loadNtripConfig`），短读/长读都进默认值，不会读到未初始化内存。
- 控制台显示路径 `store::StoreGroupReader`（`StoreKeys.cpp:275-320`）用 `index >= group_.recordFields` 把 `gnss.config` 的 `baud`（第 6 项）退回单键读取，其余 5 项按记录偏移取值；记录缺失/长度错/校验失败统一映射为 `ESP_ERR_NVS_NOT_FOUND`，因此**不会**回头去读旧散键（符合“不做旧格式兼容”），字段名、顺序、`blob(NB)` 显示与旧实现一致。
- `gnssConfigFieldSize()` 只对 `out` 返回记录里的 `outLen`（`StoreCatalog.cpp:71-75`），其余字段宽度取键表 `maxSize`，与记录的定长补齐一致。

## 写入原子性与失败语义（核对通过）

- 每次设置操作只做一次 `writeBlob`：`saveUserConfig`(`GnssModuleStore.cpp:186-202`)、`saveBaseConfig`(`GnssModuleMode.cpp:272-291`)、`net_store::save`(`NetStore.cpp`)、`saveNtrip`(`StorageModule.cpp:831-845`)。host 测试用 `nvs_shim_blob_writes() == writes + 1U` 断言，与实现一致。
- 写失败不发布新值：`cmdSetRate`/`cmdSetOut` 在 `st != kRunning && != kMaintenance` 分支先 `saveUserConfig` 成功才写 `rover.rateHz`/`out_cfg_`；两阶段路径 `tickPendingApply` 失败走原回滚；`cmdApplyGgaGate`(GnssModuleCmds.cpp:493-527)、`cmdSetBase`(GnssModuleMode.cpp:297-312)、`commitApn`(StorageModule.cpp:956-990)、`setNtripGroupCmd`(StorageModule.cpp:882-930) 都在 `writeBlob != ESP_OK` 时直接返回且不动 RAM 快照（测试 `base_v1` 注入失败断言 `after == saved`，`apn_v3` 注入失败断言视图与 `configRev` 不变）。
- 部分字段更新不会覆盖其余字段：`cmdSetBase` 读 `readBaseConfig()` 整条再打补丁；`setNtripGroupCmd`/`commitApn` 用 `ntripConfig.read()`/`apnConfig.read()` 打补丁；`apnConfig` 在启动时由 `publishNetConfig → publishApn`(`StorageModule.cpp:933-953`) 从 NVS 回填，因此首次部分写（例如只改密码）不会把 APN 写成空。
- 并发：`writeBlob` 持 `store::WriteGuard`（`StoreKeys.cpp:185-211`），关机保存窗口外/擦除期间返回 `ESP_ERR_INVALID_STATE`（调用方映射 `kIoError`）；同键的并发写为“整条覆盖”，不会出现旧的“多键写到一半”状态。同一记录的写入方各自在同一执行器上（gnss→kIo，net/ntrip→kStorage/kLink），未发现跨任务读-改-写。
- 恢复出厂：`nvs_store_erase_user()`(`components/nvs_store/NvsStore.c:481-496`) 按命名空间擦除 `gnss`/`rtk`/`net`/… ，新键自动覆盖；`gnss freset` 的 `clearGnssSettings()`(`GnssModuleMaintenance.cpp:61-79`) 擦整个 `gnss` 命名空间，随后 `resetStoredSettings()` 同步清 `preferred_baud_`/`out_cfg_`/`gga_gate_cfg_`/`base_cfg_`，无遗漏。

## 发现

### L1（Low）`ggaGatePersist` 成死状态，`kFlushGgaGate` 恒成功，门控设置失去去抖

- 位置：`main/modules/gnss/GnssModuleCmds.cpp:181-192`（`kFlushGgaGate`）、`:493-527`（`cmdApplyGgaGate`）、`main/modules/web/WebModule.cpp:561`、`:764`
- 失败场景：N6 之前门控先置 `GgaGatePersist::kPending`，由 `tickGgaGateSave()` 去抖落盘，Web 在退出/OTA 前检查 `ggaGatePersist != kClean` 决定是否先发 `kFlushGgaGate`（8fd4aa7 版 `GnssModuleCmds.cpp:555,559-593`）。现在 `cmdApplyGgaGate` 同步写 `cfg_v1`，全仓库再无 `ggaGatePersist.store(...)`（仅 `AppData.hpp:219` 的初值 `kClean` 与读取），于是：① `kFlushGgaGate` 恒回 `kOk`，Web 的两处“冲刷后再重启”分支永不进入（保护静默失效）；② `GgaGatePersist::kPending/kFailed` 不可达；③ 门控每次设置都在 kIo 上做一次 111 B `writeBlob`（含 NVS 页擦写），期间 GNSS UART/RTCM 泵停；用户快速连续调整门控（Web 滑杆/蓝牙重复设置）时写放大与停顿放大为 N 次。
- 修复建议：二者择一——(a) 恢复轻量去抖（`kIo` 内合并 100–300 ms 的多次门控变更，仅最后一次落盘，`ggaGatePersist` 继续表达 pending/failed）；或 (b) 认可即时写，删除 `ggaGatePersist`、`GgaGatePersist::kPending/kFailed`、`kFlushGgaGate` 命令与 `WebModule.cpp:561,764` 的检查，避免留下永久通过的守卫。

### L2（Low）`saveNtrip` 不做写前校验，与 `loadNtripConfig` 的严格校验不对称

- 位置：`main/modules/storage/StorageModule.cpp:831-845`（写） vs `:848-880`（读）
- 失败场景：`loadNtripConfig` 拒绝 `enable>1`、`interval>kNtripMaxGgaSeconds`、`source>2`、`port==0`、任一字段非 NUL 结尾；`saveNtrip` 无任何校验。当前所有入口都经设置注册表（`Registry.cpp:1012-1027`：host≤63、mount≤31、user/pass≤16、port 1..65535、interval 0..60、source 0..2）且 `ntripPatch` 只有 `SettingsBackend.cpp:697` 一个写者，因此**今天不可达**；但一旦新增直接命令/迁移/调试写入口写入一个越界值，该记录被静默写入，下次启动整组 NTRIP 配置（含 host/mount/账号/端口）一起回默认，故障点与设置动作相距一次重启，极难定位。
- 修复建议：在 `saveNtrip` 开头复用与 `loadNtripConfig` 相同的判定（抽成 `validNtripRecord(const NtripRecord&)`，读写共用；`net_store::save` 已是这个模式），非法即返回 `ESP_ERR_INVALID_ARG`。

### L3（Low）`commitApn` 把 `ESP_ERR_INVALID_ARG` 也映射成 `kIoError`

- 位置：`main/modules/storage/StorageModule.cpp:973-976`
- 失败场景：APN/用户名/密码含 `"`/`\`、不可见字符，或字段恰好 32 字节无 NUL 时，`net_store::save` 返回 `ESP_ERR_INVALID_ARG`；`commitApn` 统一回 `kIoError`，控制台/0x09 显示“IO 错误”，用户会去查 4G 模块而不是改输入。`store::mapStoreError()`（`StoreKeys.cpp:317-321`）已提供该映射。
- 修复建议：`const auto saved = net_store::save(...); if (saved != ESP_OK) return store::mapStoreError(saved);`（`StorageModule.cpp` 内已有 `store::` 命名空间可用）。

### N1（Nit）`StoreGroupReader::format` 对 blob 字段按 8 字节取值，越出 `field` 视图

- 位置：`main/modules/storage/StoreKeys.cpp:297-311`
- 失败场景：`out` 字段 `len = outLen` 最小可为 6（`GnssOutConfig::encode` 最少 2+0+4），`valueWidth(kBlob)` 为 8，循环仍取 `field[6]`、`field[7]`，形式上越过 `subspan` 边界（实际仍在 111 B 记录内，不会出错，且 blob 不打印该值）。
- 修复建议：对 `kBlob` 直接跳过取值（`if (key.type != fw::StoreType::kBlob) { ... }`），或 `len = std::min(len, valueWidth(key.type))`。

### N2（Nit）`cmdSetBase`/`catalogBaseConfig` 读 `base_rtcm_override_` 未持锁

- 位置：`main/modules/gnss/GnssModuleMode.cpp:297-312`、`:347-375`；写侧 `writeBaseConfig` 持 `OptionalMuxGuard`
- 失败场景：web/状态读取可能在 `cmdSetBase` 读取 override 与 `writeBaseConfig` 之间看到旧值。实际唯一跨任务写者是启动期 `resetStoredSettings`（单线程阶段），因此当前无可见后果；属隐患而非缺陷。
- 修复建议：读取侧也用 `OptionalMuxGuard`，或在注释中明确“仅 kIo 写”。

### N3（Nit）恢复出厂后 `config show` 与被拒记录都显示 `default`

- 位置：`main/modules/storage/StoreKeys.cpp:275-287`、`:240-244`
- 失败场景：`cfg_v1`/`base_v1`/`apn_v3`/`ntrip_v1` 记录存在但校验失败时，`loadKeys` 报 `failed` 并打 WARN（`Could not load gnss/cfg_v1: Invalid argument`），而 `config show` 显示 `default`，两者对同一状态给出不同措辞，现场排障容易误判为“没保存过”。
- 修复建议：记录被拒时显示 `error`（保留 `NOT_FOUND → default` 的区别），或统一注释说明该约定。

### N4（Nit）`ntrip.host` 允许 63 字符，但手机 0x12 主机字段只有 32 B

- 位置：`components/settings/src/Registry.cpp:1014`（0..63）与 `docs/protocol/phone_protocol.md` 0x12（8–39 共 32 B）
- 失败场景：Web/控制台设置 33–63 字符主机后，手机 0x12 查询按原字段宽度截断回填，手机侧看到的主机与设备实际使用的主机不一致（`phone_protocol.md` 已声明“超出旧字段宽度时按原宽度回填”，故为既有的协议约定，不是本次引入）。
- 修复建议：无需改代码；建议在审查结论中记录为已知差异。

## 冻结文件与 `docs/frozen.sha256`

- `sha256sum -c docs/frozen.sha256`：**仅** `docs/adr/ADR-0014-runtime-config.md` 与 `docs/protocol/phone_protocol.md` 两项 FAILED，其余全部 OK。
- **不更新 `docs/frozen.sha256` 是正确做法**：`AGENTS.md:83-84` 明确“`docs/frozen.sha256` 只由 Architect（Claude）重算；实现方与审计方一律不改，冻结文件有变化时在报告中列出”。实现报告 `docs/reports/N6-nvs-record-consolidation.md:41-43,68` 已列出这两份文件并说明未改哈希，符合流程。
- 需提醒 Architect 的一点：本次还修改了 `docs/adr/ADR-0010-gnss.md`（§2.10 存储目录 + 升级提示），它属于 `docs/**` 冻结范围，但**不在** `docs/frozen.sha256` 里（`grep ADR-0010` 无条目；同文件里 `main/def/GnssDef.hpp` 反而有条目），因此该文件的变化无法被冻结门禁发现。实现报告第 54 行确实把 ADR-0010 列入文档变更，但第 43/68 行“仅 2 份冻结文档”的表述会让人以为冻结面只动了 2 个文件。建议 Architect 重算时补上 ADR-0010 的条目，并把报告措辞改为“3 份冻结文档变更（其中 2 份在哈希清单内）”。

## 4G enable 与 PDP 就绪状态机（专项核对）

- 新语义：`kSetNetEnable` 在 `commitApn` 内与 APN 同一次 `writeBlob` 落盘（`StorageModule.cpp:956-990`），先提交再拨号；`netReadyToken`/`enableToken` 仅用于抑制旧 APN 的 Ready 误清（`:1018-1040`），APN 变更时 `renewEnableToken()` 换新令牌，`pollNetEnable` 只匹配同令牌才清 0 并发布 `configRev++`。禁用路径 (`applyApnGroup` → `commitApn({hasEnable=true, enable=false}, navStandby)`) 保留 APN 字段、清 token、置 `navProbeAllowed`。
- 未发现回归：`publishApn` 的 `auth` 派生（`kAutoApnAuth` → 依据 user 是否空）与 `passSet` 语义保持不变；`navProbeAllowed` 默认 `true`（`NetDef.hpp:29`），启动时 enable=1 不会误禁 Nav 探测；拨号未就绪即重启会恢复 enable=1，这是 `phone_protocol.md` N2c 节已声明的 N6 新行为（代价是配置错误时会反复拨号），属已文档化的设计变更而非缺陷。
- 唯一提醒：`kSetNetEnable` 在 `!userNvsReady || safeDefaults` 时回 `kInvalidState`（`StorageModule.cpp:1042-1050`），与旧行为一致，无变化。

## 测试缺口

1. **控制台显示路径没有场景覆盖**：`StoreGroupReader::format` 的偏移/宽度/`blob(NB)`/`default` 四类输出，仅由 `static_assert` 保证偏移，未见 host 用例断言 `config gnss` 的实际文本。建议在 `tools/main_host_check` 增一条：写入已知 `cfg_v1`/`base_v1` 后逐行比对 `config show` 输出。
2. **被拒记录后的显示一致性**：`base_v1` 长度/跨字段校验失败时，`loadKeys.failed==1` 已有断言，但没有断言随后 `config show` 的行内容（与 N3 相关）。
3. **写入门关闭期间的行为**：`store::closeWritesForErase()` 之后 `writeBlob` 返回 `ESP_ERR_INVALID_STATE`、BN 侧回 `kIoError` 且 RAM 不变，未见用例（恢复出厂与设置并发）。
4. **旧键忽略的强断言**：`ntripRecordPersistence` 覆盖了 `rtk/ntrip_cfg` 旧 blob 被忽略；`net` 侧旧键（`net/en`、`apn_v2`、`apn`/`usr`/`pwd`）是否存在同类“写了旧键后必须回默认”的断言，实现报告未明示，我未在 diff 中确认，标记为**未核实**。
5. **`gnss/baud` 与 `cfg_v1` 的交叉路径**：`persistRestoredRate()` 现在写整条记录（含 `out`/`gga_gate`），依赖“storage 先于 gnss 初始化、`out_cfg_` 已加载”这一顺序；`GnssResetCheck` 覆盖了 rate 落盘，但未见“记录已加载后恢复 rate 不覆盖 out 表”的显式断言。

## 未验证项（环境限制）

- 未执行任何构建、host 测试或烧录（任务要求只读），因此实现报告中的 `main_host_check` 场景结果、`clang-format`/`doc_check`/`g7b_check` 结论均由报告中转述，未独立复现。
- 未运行 `tools/ci/run_gates.sh`；`-fsanitize=address,undefined` 下 N1 类越界读取属形式 UB，静态分析未能证明可被 sanitizer 捕获。

FINISHED
