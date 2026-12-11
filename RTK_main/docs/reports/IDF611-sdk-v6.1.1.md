# IDF611：适配 ESP-IDF v6.1.1 报告（2026-12-11）

分支 `chore/idf-v6.1.1`。SDK 由 ESP-IDF v6.1 升到 v6.1.1（`$IDF_PATH` tag `v6.1.1`，提交 `051e4c4eb2`，v6.1..v6.1.1 共 1079 个提交，其中非 merge 716 个；提交时间 2026-06-11 至 2026-11-13）。本报告只覆盖本项目实际使用的组件（按 `RTK_main/**/CMakeLists.txt` 的 REQUIRES/PRIV_REQUIRES、`#include "esp_*"` 与 `sdkconfig.defaults*` 筛选）：bt（Bluedroid + BR/EDR，ESP32 经典款）、esp_wifi（SoftAP）、lwIP、mbedTLS（仅 X.509/SHA/Base64/WPA2-PSK，无 TLS）、esp_http_server（含 WebSocket）、app_update/OTA、nvs_flash、esp_driver_uart、esp_driver_i2c、LEDC、FreeRTOS、heap、newlib/picolibc、console、esp_system/esp_timer/espcoredump/spi_flash/esp_hw_support 等。

## 1. 与本固件相关的修复（按组件分组）

影响等级：**高** = 直接命中本项目运行路径或安全；**中** = 潜在收益/潜在行为变化需留意；**低** = 基本只涉及未用功能或其它芯片；**无** = 纯 CI/测试/文档。提交哈希取自 `$IDF_PATH` 的 `git log v6.1..v6.1.1` 输出。

### 1.1 Bluetooth（bt，ESP32 BR/EDR SPP）

| 提交 | 含义 | 影响 |
|---|---|---|
| `2a495ab2ca` | 修复 SDP 发现进行中 `esp_spp_deinit()` 导致的堆破坏：先取消 SDP 搜索再释放控制块，迟到的 SDP 响应不再写入已释放的发现数据库 | **高**。本项目 `spp_server` 在启动失败回滚路径（`SppServerInit.c` 逆序清理）会调 `esp_spp_deinit()`，此前存在同类崩溃面 |
| `71b09565c5` | 修复连接建立过程中取消 SDP 搜索的可重入崩溃：`SDP_CancelServiceSearch()` 先把 CCB 置为 `SDP_DISC_WAIT_CANCEL` 再触发断开回调，嵌套取消成为 no-op | **高**。与上一条同属 SDP 取消路径加固；本项目虽不主动发起 SDP 发现，但 SPP 配对/连接异常路径可能触及 |
| `670ef1e7aa` | 修复 SDP 发现期间 deinit A2DP/HID 的堆破坏 | 低（本项目无 A2DP/HID） |
| `a16219df1c` | AI 审查修复集：GAP/SPP/HID/L2CAP/HCI API 的参数校验（NULL bd_addr 等返回 `ESP_ERR_INVALID_ARG`）、`btc_msg_t`/`btc_spp_args_t` 零初始化、`bta_jv` enable 失败时释放 SDP 缓冲、JV disable 事件无 handler 修复（`55942b723c`） | **中**。SPP API 行为更严格；本项目传参均已校验，回归风险低 |
| `42d38ed969` | 修复 mSBC 同步字检查的越界读（HFP AG/client + btm_sco） | 低（SCO/音频未用，`BTDM_CTRL_BR_EDR_MAX_SYNC_CONN=0`） |
| `b5d3256213`、`bb47816fb1` | eSCO 包类型校验修复；stm_sco.c 内存安全/状态机/资源泄漏修复 | 低（同上，无 SCO） |
| `67368e2404` | BR/EDR 安全使用 mbedTLS 时校验对端 ECDH 公钥是否为曲线上合法点（CVE-2018-5383 类） | **中**。经典蓝牙加密链路安全加固；本项目 BR/EDR 配对走 SSP，建议 HIL 复测配对/连接 |
| `ea6df384d5`、`6eb75bbd0e`、`8ef2345e67` | ESP32 `libbtdm_app.a` 三次更新：DTM TX 缓冲泄漏、缺失的 QoS_Setup_Cmpl 事件、QoS 协商除零与 SCO 带宽检查忽略 | **中**。ESP32 控制器闭源库更新（`98c6de2d` → `e4281c14`）；QoS/SCO 相关本项目不用，DTM 泄漏属测试路径 |
| `5ed6b8dc0c` 等 BLE SMP 加固（`BT_BLE_SMP_HARDENED_REPAIRING` 等新 Kconfig） | LE 配对/bond 安全加固（BLERP 系列） | 无（`CONFIG_BT_BLE_ENABLED=n`，仅 BR/EDR） |
| 其余 ~180 个 bt 提交 | ESP32-S31/H4/C5/C6 等新芯片支持、BLE Audio/ISO、NimBLE、log compression 重构 | 无/低（不涉及 ESP32 经典款 BR/EDR 路径） |

### 1.2 Wi-Fi（esp_wifi + wpa_supplicant + esp_wifi lib）

| 提交 | 含义 | 影响 |
|---|---|---|
| `bd9b3fe1c2` | 限制 auth/deauth/assoc 帧数量，避免 TX 缓冲耗尽 | **中**。SoftAP 模式下异常客户端风暴的缓解；esp_wifi lib 更新 |
| `102d09de53` | 修复断开失败问题 | **中**。SoftAP 客户端断开路径 |
| `35d2877f3b` | 修复隐藏 SSID 时 TIM IE 偏移计算错误 | 低（本项目 SoftAP 广播 SSID） |
| `d6d42fcf87` | 修复连接事件 aid 问题与扫描阻塞 | 低（SoftAP 无 STA 连接事件路径为主） |
| `66b74915d1`、`742a8cc1ab`、`1a643df101`、`afce86cd7b`、`caaa060d55` | probe 断开时芯片无法休眠、espnow 速率覆盖、ADDBA dialog token/5G IE、扫描/WPS 连接、SoftAP 模式 espnow offchan | 低（espnow/WPS/5G 未用；休眠相关本项目不启用省电模式于 AP 路径） |
| `e739a1d8ef`、`91ff5b3e22`、`c8dc07cf02`、`1b60eab541` | rmac/chm 锁、OWE beacon 标志、OWE 过渡扫描 | 无（OWE 已关闭：`CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_*` 均 n） |
| FTM 系列（`12381e44fb`、`1b93ea4320`、`7ddd493bb5`、`052a4b8ba2`、`b95ad5669f`） | FTM 会话/校准修复 | 无（FTM 未用） |
| `4532c0a9f2`、`ad867313fe`、`f30c83058f`、`4c5df8be98`、`bd0a8f7787` 等 | vendor IE 回调、扫描 AP 数上限、扫描分组提速、兼容性改进 | 低/中（扫描参数新增 `max_scan_ap_num`、`max_offchan_duration_ms` 字段，默认值不改变现有行为） |
| `8b4e1f4539` | RSN/WPA 扫描/连接日志打印可读密码套件名 | 无（日志级别 WARN，且为 lib 内日志） |

esp_wifi 公共 API 变化（`esp_wifi.h`/`esp_wifi_types_generic.h`）：`wifi_init_config_t` 新增 `wifi_task_stack_size`（`WIFI_INIT_CONFIG_DEFAULT()` 宏已带默认值，本项目用宏初始化，无需改动）；`wifi_scan_config_t` 新增字段（默认 0 = 不限制）；`esp_wifi_set_config`/`esp_wifi_transmit`/ROC 等错误码语义微调（`ESP_ERR_INVALID_ARG` → `ESP_ERR_WIFI_MODE`/`ESP_ERR_WIFI_ARG`）。本项目只调 `esp_wifi_init/set_storage/set_mode/set_config/start/stop/deinit`，不受影响。

### 1.3 lwIP

仅 1 个提交 `8cb3743b7c`（CI：发布分支禁用 ESP32-H4 构建），对 lwIP 源码无改动。**无影响**。

### 1.4 mbedTLS

| 提交 | 含义 | 影响 |
|---|---|---|
| `ad19b932da` | mbedTLS 升到 4.1.1（子模块 `a2b32072` → `ce3f3485`） | **中**。版本升级；本项目只用 X.509 解析/SHA/Base64/WPA2-PSK 原语，4.1.x 兼容（编译通过、G3 全过） |
| `4173ed018a` | port 层加固：敏感材料（AES/GCM/XTS/ECC/SHA/CMAC/HMAC 上下文）清零 | **中**。安全加固；WPA2-PSK 派生密钥路径受益 |
| `0ffb8daf92` | `esp_ecp_check_pubkey` 公钥坐标拷贝边界 | 中（X.509/ECC 校验路径） |
| `bffba12969` | crt bundle 检查前校验证书头长度 | 低（`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE` 未开） |
| `54aaf9aebd`、`82c722ef68`、`50b8859615`、`2ea43f6f77` | 证书包内容/交叉签名回调 | 低（证书包未用） |
| `b508d7bf9b` | 交叉签名证书验证默认开启 | 低（同上） |
| AES-GCM/PSRAM/DMA 系列（`afbbbbd15d`、`613469ffe7`、`94e538c2dc`、`e5d9a7f1a5`、`da744fe061`、`bcf41920e2`、`62458d4aea`、`bd2d64bffb`、`305d434bda`） | AES-GCM 流式状态、PSRAM DMA 对齐、GDMA 重构 | 低（本项目无 TLS/AES-GCM 数据路径；WPA2-PSK 用 AES-CBC/CCM 软件实现） |
| `27e5155ce3`、`3321e2adf8` | RSA 密钥生成回退非常量时间；常量时间素数生成改为可选项 | 低（本项目不做密钥生成） |
| `9c72f7a642` | 动态缓冲消息偏移改用指针宽度类型 | 低 |

### 1.5 HTTP Server / WebSocket（esp_http_server）

| 提交 | 含义 | 影响 |
|---|---|---|
| `984ea5ad81` | 拒绝超过 UINT32_MAX 的 Content-Length（CWE-681 请求走私，SEC-102/SEC-229） | **高**。Web OTA/CA 上传端点的加固；413 拒绝超大 Content-Length |
| `b8db34d987`、`95b21dbde2`、`9cef37971c` | RFC 6455 加固：握手要求（Host/Version/Key 校验）、拒绝 RSV 位/保留操作码/分片控制帧、载荷长度编码最小性与 MSB 约束 | **高**。新增 `CONFIG_HTTPD_WS_STRICTER_RFC6455`（默认 n，本项目未开启，行为不变）；但基础校验（Sec-WebSocket-Version=13、Key 存在性）在默认路径也加强。WebUI WebSocket 客户端为标准浏览器实现，建议 HIL 复测 `/ws` 握手与帧往返 |
| `56ccb1d6b4` | 头部值长度等于缓冲区大小时正确报告截断（此前 `strlcpy` 返回值判断差一） | **中**。`httpd_req_get_hdr_value_str` 截断检测更严；本项目 WebOta/WebCa 按 `len+1` 传缓冲，语义不变 |
| `1e54a65dd6`、`11897b8d4e`、`a0140c906e` | 新增 `httpd_req_get_hdr_value_str_ptr()`/`httpd_req_get_url_query_str_ptr()` 免拷贝接口及 buf_len 校验 | 低（新 API，本项目未用） |
| `108ce44b89`、`60af827ba5` | 头部查找 helper 重构与测试 | 无 |

`esp_http_server.h` 公共枚举 `httpd_ws_type_t` 仅格式调整（值不变）。本项目使用的 `httpd_ws_send_frame`/`ws_post_handshake_cb`/`httpd_req_get_hdr_value_*` 接口签名未变；`CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT` 仍存在且行为不变（`httpd_uri.c:339-366` 逻辑与 v6.1 相同）。

### 1.6 OTA / app_update / bootloader

`components/app_update` 无提交。`esp_https_ota` 两个提交（`69cfd68b85`、`bea13088b2`）只涉及 HTTPS OTA（本项目用本地/SoftAP OTA，未用 esp_https_ota）。bootloader_support：`66f79e57f8`（bootloader 体积优化）、`29966899df`（格式说明符修复）、`939043ea83`（应用区保护不再依赖 bootloader 配置）——ESP32 通用路径小幅整理，bootloader 构建通过。`175cf9a521`（CPLL/4 作 80M flash 时钟）只涉及 ESP32-S31。**低**。

### 1.7 NVS（nvs_flash）

| 提交 | 含义 | 影响 |
|---|---|---|
| `49a52f5b68` | deinit 时先擦除句柄再删除 | **中**。NVS 句柄生命周期加固；本项目 `nvs_store` 正常使用路径不受影响 |
| `c6f6185613` | 分区 deinit 时清理遗留句柄（`nvs_flash.h` 新增导出） | 中 |
| `9c6afedbe1` | 加密分区销毁时清零 XTS 上下文（AES 轮密钥残留 DRAM） | 低（本项目未启用 NVS 加密） |
| `c3fc203f8a`、`83f0acc565` | 文档修正 | 无 |

NVS 键/命名空间无变化，已出厂设备数据兼容性不受影响（无需 `LegacyMigration`）。

### 1.8 UART（esp_driver_uart）

| 提交 | 含义 | 影响 |
|---|---|---|
| `1287ddefd6` | 初始化时恢复残余时钟（residual source clock）：修复 UART 在时钟源被他人管理/释放后初始化失败或波特率错误 | **中**。控制台 UART0 与 GNSS/AtEngine UART 均经 `uart_driver_install`；ESP32 上时钟管理变化可能影响 2 Mbaud 控制台与 460800 GNSS 口，建议 HIL 复测 |
| `052731a91a` | 睡眠模式电流消耗降低（UART 睡眠路径） | 低（本项目不进 light sleep） |
| `1709f4bbdf`、`3e32cfa041` | UHCI 新功能/修复 | 无（未用 UHCI） |

`uart.c` 中 TX 阻塞语义未变（`tx_mux`/`tx_ring_buf`/`tx_fifo_sem` 仍为 `portMAX_DELAY`，行号 1646/1673 → 1717/1748，`NetModule.cpp` 注释中的行号引用已过期但语义仍准确）。

### 1.9 I2C / LEDC / GPIO

- `e617c2d1f2`：含原子变量的驱动对象（i2c master bus 等）改从内部 SRAM 分配（PSRAM 上原子访问保序弱化的硬件行为）。本项目无 PSRAM，**中**（正向加固，`I2cBus`/充电芯片路径行为不变）。
- LEDC：仅测试/pytest 改动，**无**。
- `esp_driver_gpio`：1 个提交（CI），**无**。

### 1.10 FreeRTOS / heap / newlib

| 提交 | 含义 | 影响 |
|---|---|---|
| `08986fd5b5`、`ddc9998edc` | heap 任务统计：realloc 前重置 alloc_stat、current_usage 减法修正 | 低（仅堆追踪统计，`CONFIG_HEAP_TASK_TRACKING` 未开） |
| `65b14fd5ff`、`4072772456`、`73605a9a52` | 任务追踪锁改临界区、栈深 0 防栈破坏、calloc 追踪 | 低（同上，追踪未启用） |
| `1e51e9a601`、`f4e2db1630` | RISC-V ZCMP 中断阈值恢复、ESP32-P4 HWLP 状态条件 | 无（esp32c3 为 RISC-V 但 ZCMP 是 P4/C5 类特性；P4 非本项目目标） |
| picolibc（`de3b5843ed` 等） | C5 ECO4 ROM 函数、timespec_get/errno 整理 | 无/低 |

FreeRTOS 内核（xtensa/esp32 路径）无实质改动；`StackType_t` 仍为 `uint8_t`（`StaticTask.hpp` 注释仍成立）。

### 1.11 esp_system / esp_timer / spi_flash / espcoredump / esp_hw_support

| 提交 | 含义 | 影响 |
|---|---|---|
| `0da6fc569a`、`d11ebac1df` | esp_timer 任务派发停滞修复（ISR 派发与任务派发竞争导致定时器不再唤醒）与重启到期竞态 | **高**。esp_timer 是系统核心；本项目 `IndicatorModule` 等使用 esp_timer，派发停滞属严重故障面，升级直接受益 |
| `21c4f307de`、`97f9a36b2d`、`abc386e154` | esp_timer dump 缓冲溢出修复 | 低（dump 路径） |
| `043180fcfd` | `timer_process_alarm` 符号保留（ldgen） | 低（链接期） |
| `96349ed26d` | 镜像头段数检查（magic + segment_count ≤ ESP_IMAGE_MAX_SEGMENTS） | **中**。OTA/启动镜像校验加固 |
| `d469e0ef66` | panic 只在首次进入时断入调试器 | 低 |
| `44d6c77401` | ROM mmap 页表按 ROM 搜索区域定尺寸 | 低 |
| `86c3a1fbc7` | program/erase 路径保留在 IRAM | 低（c2/c3/c5/c6 路径） |
| `7e808c82ea`、`aaccbdd47c` | flash 操作期间关闭分支预测（仅 `SOC_BRANCH_PREDICTOR_SUPPORTED` 目标：c5/c61/h4/p4/s31） | 无（ESP32 无分支预测器） |
| `b8fbf278c7`、`543af63e1d` | coredump 任务计数与告警修复 | 低（coredump 写 Flash 路径，`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y` 启用中） |
| `2c4a1837d1` | deep sleep `s_phy_int_mux` 死锁修复 | 低（本项目不用 deep sleep） |
| esp_hw_support 其余 ~80 提交 | ESP32-S31/H4/P4 时钟树/PM/retention、RAM 优化 | 无/低（ESP32 经典款路径无实质改动；`0b2dbac81b` 移除 esp_hw_support→pm 依赖属构建整理） |

### 1.12 console / esp_console

`components/console` 与 `console_commands` 在 v6.1..v6.1.1 无提交。**无影响**。`Console.cpp`/`esp_console_common.c` 注释引用的行号（commands.c:156-160、esp_console_common.c:93-94）在 v6.1.1 仍准确。

## 2. Kconfig / API 变化

- **新增** `CONFIG_HTTPD_WS_STRICTER_RFC6455`（esp_http_server，默认 n）：更严 RFC 6455 校验。本项目未设置，保持默认宽松模式（与 v6.1 行为一致）。
- **新增** `CONFIG_BT_CLASSIC_ENABLE_ENC_KEY_SIZE_CTRL_VSC`（默认 y，向后兼容旧 `BT_ENC_KEY_SIZE_CTRL_VSC` choice）；旧 `BT_ENC_KEY_SIZE_CTRL_*` choice 标记 deprecated 但仍可用。本项目未显式设置，生成配置中两者均按默认解析（`BT_CLASSIC_ENABLE_ENC_KEY_SIZE_CTRL_VSC=y`），行为与 v6.1 一致。
- **重命名**（仅影响显式设置者）：`BT_CTRL_BR_EDR_SYNC_TX_BUF_NB` → `BT_CTRL_BR_EDR_STATIC_SYNC_TX_BUF_NB` + 新增 `BT_CTRL_BR_EDR_DYNAMIC_SYNC_TX_BUF_NB`；`BT_CTRL_BR_EDR_SYNC_RX_BUF_NB` → `BT_CTRL_BR_EDR_STATIC_SYNC_RX_BUF_NB` + 新增 `BT_CTRL_BR_EDR_SYNC_RX_BUF_NB_PER_LINK`。本项目 `sdkconfig.defaults*` 未设置这些项（`BT_CTRL_BR_EDR_MAX_SYNC_CONN=0`，SCO 关闭），新默认值（dynamic TX=0、per-link RX=0）与旧默认一致，无 RAM 变化。
- **新增** `BT_OSAL_ENABLED`/`BT_OSAL_USE_ESP_TIMER`（默认 n）、`BT_BLE_SMP_HARDENED_REPAIRING` 等 LE SMP 选项（默认 y 但 `depends on BT_BLE_SMP_ENABLE`，本项目 BLE 关闭）、`BT_PRF_TASK_*`（BLE profiles，默认关）。生成配置确认：`CONFIG_BT_PRF_TASK_ENABLED is not set`。
- **移除**：`app_trace` 的 `APPTRACE_UART_*_GPIO` range 约束（未用 app_trace）。
- **API**：`wifi_init_config_t.wifi_task_stack_size` 新字段（宏默认）；`wifi_scan_config_t` 新字段（默认 0）；`esp_http_server` 新增 `*_ptr()` 免拷贝接口；`nvs_flash.h` 新增 deinit 清理导出。本项目未使用受影响接口。
- `sdkconfig.defaults*` **无需改动**：所有本项目设置的符号在 v6.1.1 仍存在且语义不变；G3-sdkconfig-fresh 通过（生成配置与 defaults 一致）。

## 3. 仓库改动

| 文件 | 改动 |
|---|---|
| `.github/workflows/gates.yml` | idf 作业容器 `espressif/idf:v6.1` → `espressif/idf:v6.1.1`；注释与 Unity 步骤名同步为 v6.1.1。**Unity 子模块提交未变**（v6.1 与 v6.1.1 均为 `bf560290f6020737eafaa8b5cbd2177c3956c03f`，`git ls-tree` 核实），故 fetch 的提交保持不变 |
| `RTK_main/AGENTS.md` | §1 SDK 版本 `ESP-IDF v6.1` → `ESP-IDF v6.1.1` |
| `RTK_main/docs/frozen.sha256` | AGENTS.md 哈希随上文改动重算（沿用 91138bf/f45ee02 的先例：改冻结文件即同步重算清单） |

代码与 `sdkconfig.defaults*` 无改动：v6.1.1 未引入需要适配的编译错误或行为回归（见 §4）。历史报告与 `docs/handoff/` 中的 v6.1 字样按任务要求不改写。

## 4. 门禁结果

`tools/ci/run_gates.sh --prefix idf611`（本地，`$IDF_PATH=~/esp/esp-idf-v6.1` @ v6.1.1，目标 esp32 + esp32c3），**49 项全部 PASS，0 FAIL**：

| 门禁 | 结果 |
|---|---|
| G1-frozen | PASS |
| G2-host / G2b-host-asan | PASS / PASS |
| G2-app_fw、G2-services、G2-stream_demux、G2-bt_reconnect、G2-cli、G2-gnss、G2-nvs_store、G2-web_proto、G2-settings、G2-ota、G2-cellular、G2-main_host_check、G2-t13_host_check（及各自 G2b ASan） | 全部 PASS |
| G2-gnss-all / G2b-gnss-all-asan | PASS / PASS |
| G2-webui-certs | PASS（7 tests；首次运行因本机未装 WebUI npm 依赖失败，`npm ci` 后通过，与 SDK 升级无关） |
| G5-format | PASS |
| G6-doc_check / G6b-arch_lint / G6c-arch_lint_tests | PASS / PASS / PASS |
| G3-idf、G3-sdkconfig-fresh | PASS / PASS |
| G3-idf-trace-off / wifi-off / ota-off / production / console-none / none-wifi | 全部 PASS |
| G3b-rtk_pure-esp32 / G3b-rtk_pure-esp32c3 | PASS / PASS |
| G5b-tidy | PASS |
| G7b-runtime / G7c-no-cli-deps | PASS / PASS |

全部 9 个 IDF 构建日志（主构建 + 6 个变体 + rtk_pure esp32/esp32c3）`warning:` 计数为 0。产物：`rtk_main.bin` 1,659,440 B（DEV 档）、production 档 1,605,952 B、bootloader 24,256 B。

## 5. 未验证项（需台架 HIL，本任务不执行）

> 2026-12-11 更新：下列各项已在 P2 台架复测，结果见 [HIL 报告](HIL-idf611.md)，全部 PASS。HIL 未覆盖的部分：Wi-Fi 客户端连接/断开风暴、`/ws` ping/pong 与二进制帧单项、OTA 超大 Content-Length 拒绝路径、OLED、GNSS fifo_ovf 基线逐项对照。

1. **SPP 链路**：SDP 取消/deinit 加固（`2a495ab2ca`、`71b09565c5`、`a16219df1c`）与 ESP32 bt lib 更新（`ea6df384d5` 等）——复测 SPP 连接/断开/重连、配对（SSP）、并发双连接（`BTDM_CTRL_BR_EDR_MAX_ACL_CONN=2`）、异常断开后 deinit 回滚路径。
2. **Wi-Fi SoftAP**：`bd9b3fe1c2`/`102d09de53` 等 lib 更新——复测 SoftAP 启停、客户端连接/断开风暴、网页配置门户（`/`、`/ws`、OTA 上传）。
3. **WebSocket**：httpd RFC 6455 加固——用 WebUI 复测 `/ws` 握手、文本/二进制帧、ping/pong、关闭流程（严格模式未开启，预期行为不变）。
4. **UART**：`1287ddefd6` 残余时钟恢复——复测 2 Mbaud 控制台长输出、GNSS 460800 baud 持续接收（对照 2026-11-30 fifo_ovf 基线）、AtEngine 4G 模块写钩子。
5. **esp_timer**：派发停滞修复——复测指示灯模块定时行为与系统定时器负载下的稳定性。
6. **OTA**：`96349ed26d` 镜像头校验 + `984ea5ad81` Content-Length 拒绝——复测 SoftAP OTA 上传（含超大 Content-Length 拒绝路径）与回滚（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`）。
7. **I2C/充电**：`e617c2d1f2` 内部 SRAM 分配——复测 SGM41513 充电芯片读取与 SH1106 OLED（如走 I2C）。
8. **NVS**：已出厂设备数据升级兼容（键无变化，预期无需迁移，但建议实测旧设备升级后可读配置）。

## 6. 结论

v6.1.1 对本固件是纯补丁级升级：无 API 破坏、无 Kconfig 必改项、无 sdkconfig.defaults 改动；收益集中在 Bluedroid SDP/SPP 堆破坏修复、esp_timer 派发停滞修复、httpd/WS 与 Content-Length 安全加固、ESP32 bt lib 更新。全部门禁通过；§5 主要路径已经 [HIL](HIL-idf611.md) 复测通过，§5 更新说明所列未覆盖项不阻塞合入。