# P2 交接测试固件 V3.1.1

基于原交接固件提交 `224f94d`，使用 ESP-IDF v6.1 为 ESP32 单独构建。仅在 `builds/handoff-v311/source/CMakeLists.txt` 的构建快照中将 `RTK_FW_VERSION` 改为 `V3.1.1`。交付件为 `builds/RTK-P2-handoff-V3.1.1.zip`，包含新应用镜像、同步更新的 PDF 手册与 `SHA256SUMS`。串口烧录辅助镜像和内置 MQTT CA 沿用原包。

- **PASS** `idf.py -B builds/handoff-v311/idf … reconfigure build`。生效的 `sdkconfig.json` 与原交接构建逐项一致。CMake 配置警告与原构建同类，未发现编译器警告。应用镜像为 1,809,424 字节，最小应用分区剩余 8%。详见 `builds/handoff-v311/build.log`。
- **PASS** `esptool --chip esp32 image-info`。镜像描述符为 `V3.1.1`，校验和及验证哈希有效。详见 `builds/handoff-v311/image-info.log`。
- **PASS** `unzip -t` 与解包后的 `sha256sum -c SHA256SUMS`。旧包的三个串口辅助镜像及 MQTT CA 逐字节一致，沿用的 CA 存在于新应用镜像中。PDF 的版本号、文件名、镜像大小及校验摘要与交付件一致。详见 `builds/handoff-v311/zip-test.log` 和 `builds/handoff-v311/sha256-test.log`。
- **FAIL（预期差异）** 构建快照的 `sha256sum -c docs/frozen.sha256` 仅报告 `CMakeLists.txt`。已比对其原始内容符合 `224f94d` 的冻结哈希，快照差异只有 `RTK_FW_VERSION` 一行。详见 `builds/handoff-v311/frozen.log` 和 `builds/handoff-v311/version-only.diff`。
- **NOT_RUN** 实机 OTA、串口烧录与设备上报验证。

## 整机 OTA 交付

同事的设备为整机，仅支持 OTA。另生成 `builds/RTK-P2-handoff-V3.1.1-OTA.zip`，包内包含与前版逐字节一致的应用镜像、供 MQTT 联调核对的 CA、SHA-256 清单和整机 OTA 手册。手册提供 OLED 或 Nav App 进入 Wi-Fi 配置的方式、网页上传和升级后版本核对，说明自动回滚取决于整机已有的 bootloader。

- **PASS** `unzip -t`、解包后 `sha256sum -c SHA256SUMS`、`cmp` 与包内文件清单检查。应用镜像为 `V3.1.1`，包内只有一个 `.bin`。使用 `pdftotext -layout` 核对手册中的升级入口、版本和上传文件名。校验日志位于 `builds/handoff-v311/ota-only/`。
- **NOT_RUN** 同事整机的实际升级、启动与版本上报。

## Nav App 接口说明修订

已更新整机 OTA 交接包中的 PDF，并在 `builds/P2-软件对接手册-V3.1.1-OTA.pdf` 提供独立文件。说明设备 SN 同时作为 Broker 的 Client ID 和 Username，记录 0x34 作为 CA 分包消息号，定义 0x33 v2 的连接状态与失败原因，删除「测试固件升级与验证」附录。0x33 v2 和 0x34 属于后续固件与 App 联调接口。

- **PASS** `unzip -t`、`sha256sum -c SHA256SUMS`、`diff -qr`。修订前后固件目录逐字节一致。用 `pdftotext -layout` 验证新状态表及 0x34 说明，并确认已删除附录。验证记录位于 `builds/handoff-v311/ota-doc-revision/`。

## 2026-12-08 交接手册同步与 CA 上传设计

新手册 `docs/handoff/sw-2026-12-08/P2-software-handoff.md` 以 V3.1.1 整机 OTA 修订版为底稿，交平台同事联调和完善服务器。本次只改文档，未改固件，也未重新打包。

- 新增 0.1：`main@3eab26d` 已完成但未打包的 N3d、N5、N6、N7、N8 及其联调影响，其中 N6 不兼容旧配置格式，从 V3.1.1 升级后 MQTT 配置回到默认值。
- 新增 0.2：核对固件现状。CA 只在编译期嵌入（`main/CMakeLists.txt:87-105`），由 `MqttClient` 按哈希上传到 EC600U UFS。蓝牙、网页和 MQTT 三个上传入口都没有代码，`thingsboardCaState()` 恒返回未导入（`main/modules/bt_link/BtLinkModule.cpp:71`）。
- 修订 1.4 蓝牙 0x34：每条子命令加 `target`（MQTT/NTRIP/HTTP），INFO 应答补齐字段布局，结果码与其余通道统一。
- 修订 2.6 MQTT `cfg.ca.*`：三类目标、证书状态、分页上限，MQTT 目标采用两段提交并在失败时回滚。
- 新增第三部分：客户固件与后续测试固件不再内置 CA。证书存入 cfg 分区（标签 `spiffs`，NVS 格式）的 `ca` 命名空间，每类一条原子 blob。不覆盖内置 CA，也不新增分区，因为分区表无法经 OTA 更新。另外定义了 3.3 校验顺序、3.4 三通道结果码、3.5 网页接口、3.6 待决事项和 3.7 分工与测试证书。
- **PASS** 本机 OpenSSL 4.1.1 实测 3.7 中有效 CA、过期 CA、叶子证书三条生成命令，叶子证书 `openssl verify` 通过且 `CA:FALSE`。
- **PASS** PDF 交接包 `builds/handoff-1208/RTK-P2-handoff-2026-12-08.zip`（SHA-256 `b3da7f21…d6ee2e`）：`uv run --with weasyprint --with markdown` 执行 `builds/handoff-1208/render.py` 生成 A4 15 页手册，字体全部内嵌；附 V3.1.1 固件与测试 CA，`sha256sum -c` 通过。
- **NOT_RUN** EC600U 对多证书 PEM 的支持未经 HIL 确认。

## 2026-12-08 V3.1.2 交接包（CA1–CA3）

用户确认：0x33 v2（APP-09）本次不实现，手册中标为协议预留；版本号定为 `V3.1.2`。分支 `release/v3.1.2`，`02539b7` 在 `main@75b8b7b` 上只改 `RTK_FW_VERSION` 并重算该文件冻结哈希。手册 `docs/handoff/sw-2026-12-08/P2-software-handoff.md` 改为随附 V3.1.2：§0 变化表与升级/首次导入 CA 步骤、§0.2 CA 与 Nav 接口现状、APP-06 按 N3d 改为可编辑身份、新增 APP-13 证书页、0x33 v2 标注未实现、`dev.caps` 15 项与 `dev.ca` 事件、§3.7 CA3 已完成。

- **PASS** `idf.py -B builds/rel-v312/idf build`（默认 DEV 档，`CONFIG_RTK_MQTT_CA_PEM=""`），0 warning，镜像 1,722,896 B；`esptool image-info` 版本 `V3.1.2`、校验和与验证哈希有效（`builds/rel-v312/build.log`、`image-info.log`）。
- **PASS** 交接包 `builds/rel-v312/RTK-P2-handoff-V3.1.2.zip`（SHA-256 `32959d3b…5e69628b`）：手册 PDF 15 页、CA3 平台确认清单 PDF、OTA 镜像 `f99a20d7…2d7f8b26`、测试 VPS CA（与 V3.1.1 包逐字节一致）；解包 `sha256sum -c` 通过，镜像与构建产物 `cmp` 一致。
- **NOT_RUN** 主机测试与完整门禁（相对已过门禁的 `75b8b7b` 仅版本字符串变化）；台架整机 OTA 升级到 V3.1.2、导入 CA 后上线与 `dev.caps` 15 项核对，待用户执行后再发出。

## 2026-12-08 V3.1.2 补充：0x33 v2/v3（TLS 开关、上报间隔与 MQTT 状态/原因码）

按用户确认的方案在 `release/v3.1.2` 上补齐蓝牙 `0x33` v2（91 B，APP-09 MQTT 状态与失败原因）与 v3（94 B，APP-07 TLS 开关与 APP-08 上报间隔），放开 `mqtt.tls`/`mqtt.interval` 的手机写权限，保持 86/88/89/91 B 兼容，并同步更新 `docs/protocol/phone_protocol.md`（已重算该文件冻结哈希）与 `docs/handoff/sw-2026-12-08/P2-software-handoff.md`。

- **PASS** `tools/ci/run_gates.sh --prefix v312-0x33 --skip-tidy`（46/46 PASS）：冻结校验、`test/services`（含新增 0x33 v0–v3 路由测试）、`test/settings`、`test/cellular`（含 `testPhoneStatus`）、`tools/main_host_check`（253/253，普通 + ASan/UBSan）、其余全部主机套件、格式检查、`doc_check`、全部 9 份 ESP-IDF 目标构建（0 warning）、`g7b_check` 与 `no-cli-deps`。
- **PASS（改动范围）** `clang-tidy` 对 `PhoneCompatService.cpp`（0 错误）与 `MqttProto.hpp::phoneStatus()`（0 错误）无新增告警；全仓 `G5b-tidy` 仍含与本次无关的既有告警。
- **PASS** 新 V3.1.2 镜像 `builds/v312-0x33-idf/rtk_main.bin`（1,723,584 B，SHA-256 `6375baca…ae3d792b`，`CONFIG_RTK_CONSOLE_PROFILE_DEV=y`，`CONFIG_RTK_MQTT_CA_PEM=""`，`esptool image-info` 版本 `V3.1.2` 有效）；交接包 `builds/rel-v312/RTK-P2-handoff-V3.1.2.zip`（SHA-256 `97660bbf…cafb23f9`，含 16 页手册 PDF、CA3 平台确认清单 PDF、`rtk_main-V3.1.2-ota.bin`、`test-vps-mqtt-ca.pem` 与 `SHA256SUMS`）解包校验与逐字节 `cmp` 均通过。
- **PASS** 真机台架 HIL（P2 v1.41 `1826M0056` + EC600U，见 `docs/reports/HIL-v312-0x33v3.md`）：SoftAP OTA 升级到 `V3.1.2`（17.79 s）；蓝牙 SPP 验证 `0x33` v0/v1/v2/v3/future 查询、v3 单帧切 TLS+端口+间隔、`0xFF`/0 保持、v2 回写兼容、5 项负向拒收、`interval_s=10` 实测周期 `[10023, 10005, 10040] ms`、`sys reboot` 重启保持、错账号 `conn:5` → `mqtt_state=4, mqtt_error=3`、`enable=0` 清零及原配置恢复（5 s 周期 `[5022, 5007] ms`）。物理拔电断电与真实 Nav App 界面未测；本地改动尚未 `git commit`/`push`，待确认后提交。
