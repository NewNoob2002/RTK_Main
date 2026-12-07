# CA1 固件侧 CA 导入验收

## 改动清单

- `main/Kconfig.projbuild`、`main/CMakeLists.txt` 将 `RTK_MQTT_CA_PEM` 默认设为空。显式路径保留文件大小校验、SHA-256 命名和构建时嵌入。
- `main/modules/ca/CaStore.*` 和 `CaVerify.*` 实现三个目标、40 B 小端 Blob 头、单一上传事务与七步校验。固件使用 mbedTLS，主机使用 OpenSSL。启动从 `spiffs` 的 `ca` 命名空间恢复摘要与全部证书有效期的交集。`freset` 保留三个目标，`mqtt_new` 预留给 CA3。
- `main/modules/ca/CaCmds.*`、`main/app/ConsoleRegistration.hpp`、`main/app/ConsoleSetup.cpp` 注册诊断命令。DEV 和 PRODUCTION 可查询，DEV 可删除。
- `main/modules/net/NetModule.*`、`MqttClient.*`、`NetCmds.cpp` 按摘要前 16 位构造 `UFS:n3a_<16hex>.pem`。证书变更与删除刷新绑定并触发重连。默认构建下，未导入 CA 时拒绝 TLS 拨号，`mqtt status` 显示 `no CA imported`。
- `main/modules/web/WebCa.*`、`WebServer.cpp`、`WebModule.hpp` 注册 `GET /ca/info`、`POST /ca`、`POST /ca/delete`，增加三个 URI 槽。上传读取原始 PEM，支持可选 `X-Ca-Sha256`。
- `main/modules/ca/CaPhone.*`、`main/modules/bt_link/BtLinkModule.cpp`、`BtLinkSessions.cpp`、`components/link_core/private_include/PhoneCompatService.hpp`、`components/link_core/services/PhoneCompatService.cpp` 接入 `0x34` 五条子命令和 `0x33` 真实状态。合法目标缺省时，INFO 返回结果 0 和 40 个零字节，DELETE 返回 10。
- `main/app/BootFlow.cpp` 启动期加载摘要；蓝牙 `0x34 END/DELETE` 按需在 core 0 启动单次 4,096 B 临时任务，完成后自删除回收。`main/modules/fence/FenceModule.cpp` 发布校验时钟，可靠时间就绪后动态重判证书状态。
- `tools/g7b_check/heap_allowlist.txt` 登记 `main/modules/ca/CaStore.cpp`（第 3 档：非实时单会话 4,137 B 暂存，锁外分配与释放）。
- `tools/main_host_check/CMakeLists.txt`、`CaFixtures.hpp`、`CaCheck.cpp`、`MainHostCheck.cpp`、`WebModuleCheck.cpp`、`ConsoleProfileCheck.cpp` 加入证书夹具以及存储、协议、虚拟调制解调器和控制台回归。

## 内存与执行路径

以任务开始时的 `main`（`d6a325991eca0ec3d4f1ca38179478a70e938008`）为基线，使用 ESP-IDF 6.1 和各自干净的默认 `SDKCONFIG`。链接 map 由 `python -m esp_idf_size --format json2` 汇总。对象尺寸来自 `llvm-dwarfdump --name=NetBlock` 和 `--name=FenceModule`，镜像大小来自 `stat`。

| 项目 | 基线 B | CA1 B（优化后） | 增量 B |
| --- | ---: | ---: | ---: |
| Flash Code | 1,189,856 | 1,218,840 | +28,984 |
| Flash Data | 317,456 | 320,976 | +3,520 |
| Flash Code + Data | 1,507,312 | 1,539,816 | +32,504 |
| 静态 DRAM | 100,329 | 100,937 | +608 |
| IRAM | 115,399 | 115,399 | 0 |
| APP 镜像 | 1,677,904 | 1,710,432 | +32,528 |
| `NetBlock` | 10,304 | 10,304 | 0 |
| `FenceModule` | 2,800 | 2,800 | 0 |

- 评审优化（+13,088 B → **+608 B**，节省 12,480 B 常驻 DRAM）：
  1. `NetModule` 不再持有 4,136 B 常驻 PEM 缓冲；`MqttClient` 在 `kCaList`/`kTlsCa` 仅使用路径与长度，仅在 UFS 缓存未命中执行 `kCaUpload` 期间经 `ca::acquireMqttPem`/`releaseMqttPem` 借用唯一会话缓冲（遇忙退避重试、结束或断链即归还）。
  2. `CaStore` 唯一的 4,137 B 会话缓冲改为第 3 档按需分配（锁内占位、锁外 `malloc`/`free`，登记 `tools/g7b_check/heap_allowlist.txt`），启动读取、提交、取消、超时、断线与 AT 上传结束即回收，稳态零常驻堆占用。
  3. 蓝牙 `0x34 END/DELETE` 移除常驻 4,096 B 静态任务栈与 TCB，改由 `startWork()` 按需在 core 0 创建单次任务执行 `servicePhoneWork()` 后自删除回收。
- 设备运行时的真实堆高水位、mbedTLS 解析峰值与任务栈余量为 `NOT_RUN`（待台架 HIL 实测）。

## 最终验收

以下命令在 `RTK_main/` 运行。日志位于 `builds/ca1-logs/`。

首次 G7b 失败时，链接图显示 `CaVerify.cpp.obj` 经 `std::string_view::substr()` 引用 `std::__throw_out_of_range_fmt`，从而拉入 `libstdc++.a(functexcept.o)`。PEM 扫描与 HTTP 查询参数解析现用已检查边界的 `remove_prefix()` 和 `remove_suffix()` 切分。默认固件复建后的 `rtk_main.map` 已无这两个引用，复验日志 `g7b.recheck.log` 记录 `G7b PASS`。各档构建、主机测试和静态门禁的复验结果位于 `*.recheck.log`。

| 检查 | 结果 | 证据 |
| --- | --- | --- |
| 相关主机回归（含 `test_mqtt`） | `PASS` | `host.memory.tests.log` 29/29 + `cellular.memory.tests.log` 1/1 |
| 同一组主机回归，ASan/UBSan | `PASS` | `host-asan.memory.tests.log` 29/29，`UBSAN_OPTIONS=halt_on_error=1`（验证无泄漏/无 UAF） |
| 默认、trace-off、wifi-off、production、console-none、none-wifi | `PASS` | 独立 SDKCONFIG 和对应 `*.memory.build.log`，六档各 0 warning |
| 显式嵌入测试 CA 的 DEV 构建 | `PASS` | `embedded.memory.build.log` 0 warning |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/ca1-idf` | `PASS` | 放行 `CaStore.cpp` `malloc`/`free`（第 3 档），0 `__cxa_guard`，ELF 异常/RTTI 6/6 白名单 |
| `clang-format --style=file --dry-run --Werror` | `PASS` | 全部改动和新增 C/C++ 文件 0 格式错误 |
| `python3 -I tools/doc_check/doc_check.py --base main` | `PASS` | 改动函数 105 个，不合格 0 个 |
| `sha256sum -c docs/frozen.sha256` | `PASS` | 168/168 冻结文件未改动 |
| 改动翻译单元 `clang-tidy` 基线对比 | `PASS` | 0 类新增诊断 |

普通和 ASan/UBSan 共用以下构建目标及 CTest 过滤式。ASan/UBSan 配置沿用项目门禁的 `-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g` C++ flags，C 和链接 flags 为 `-fsanitize=address,undefined`。

```sh
cmake -S tools/main_host_check -B builds/ca1-host -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake -S tools/main_host_check -B builds/ca1-host-asan -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g' \
  -DCMAKE_C_FLAGS='-fsanitize=address,undefined' -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
for host_dir in builds/ca1-host builds/ca1-host-asan; do
  cmake --build "$host_dir" --target ca_check main_concurrent main_preempt \
    web_module_check web_module_portal_off_check boot_alloc_check_on boot_alloc_check_trace_off \
    boot_alloc_check_gnss_off boot_alloc_check_all_off template_check gnss_stream_check fence_check \
    console_profile_check console_profile_check_production console_profile_check_none
  UBSAN_OPTIONS=halt_on_error=1 ctest --test-dir "$host_dir" -j 4 --timeout 20 --output-on-failure \
    -R '^(ca_check|main_(concurrent|preempt)_(phone_ca|phone_mqtt_config|mqtt_ca|wifi_mqtt_allowed|mqtt_persistence|factory_reset|phone_gsm_config|phone_ntrip_query_writeback)|web_module(_portal_off)?_check|boot_alloc_(on|gnss_off|trace_off|all_off)|fence_check|console_profile_check(_production|_none)?|gnss_stream|template_module)$'
done
```

ESP 构建使用 `IDF_COMPONENT_MANAGER=0`、`GIT_ALLOW_PROTOCOL=file`。构建命令形式为 `idf.py -B builds/ca1-<档> -DSDKCONFIG="$PWD/builds/ca1-<档>/sdkconfig" build`。配置开始时用 `-DSDKCONFIG_DEFAULTS='sdkconfig.defaults;<附加配置>'` 选择对应附加配置。

- `idf` 使用 `sdkconfig.defaults`，`RTK_MQTT_CA_PEM` 为空。
- `trace-off` 和 `wifi-off` 使用各自 `builds/ca1-*/extra.defaults`，分别设 `CONFIG_RTK_TRACE_ENABLE=n`、`CONFIG_RTK_WIFI_CONFIG_ENABLE=n`。
- `production`、`console-none` 和 `none-wifi` 使用 `configs/` 下的同名 `.defaults`。
- `embedded` 的附加配置将 `CONFIG_RTK_MQTT_CA_PEM` 指向 `main/modules/net/certs/test-ca.pem`。

主机验收包括有效和过期 CA、叶子、超长、垃圾、非证书 PEM、CRC32/SHA-256 失配、链上日期及 CA 属性、五证书拒绝、三目标持久化和 `freset`。协议用例覆盖 HTTP 状态码和 JSON、蓝牙 512 B 分片和跨轮接收、超时、断线、排队 END 取消、`0x33` 状态，以及 TLS 无 CA 拒拨、两次 CA 导入后的 UFS 文件变化和删除后拒拨。

## 契约细节与未验证项

- `0x33` 扩展中的 `ca_custom` 采用任务卡允许的兼容语义。MQTT 已导入且状态为 `valid` 或 `time_unknown` 时为 1，详细状态由 `0x34 INFO` 返回。
- CN 以第一张证书中的可显示 UTF-8 前缀输出，限 64 字节。固件现场验证、EC600U 多证书链、Flash 断电恢复和运行时内存高水位为 `NOT_RUN`。
- 硬件烧录、串口操作、联网下载、提交和推送均为 `NOT_RUN`。
